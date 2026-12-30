/******************************************************************************
	Copyright (C) 2016-2026 DistroAV <contact@distroav.org>
	Assisted-by: Claude:claude-sonnet-5.5

	This program is free software; you can redistribute it and/or
	modify it under the terms of the GNU General Public License
	as published by the Free Software Foundation; either version 2
	of the License, or (at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, see <https://www.gnu.org/licenses/>.
******************************************************************************/

#include "plugin-main.h"
#include "network-monitor.h"
#include "network-monitor-dialog.h"
#include "config-notifier.h"
#include "ndi-network-report.h"
#include "obs-support/obs-websocket-vendor.hpp"
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <algorithm>
#include <sstream>
#include <iomanip>

namespace {
// Shown in place of live sender/receiver status while monitoring is switched off.
const char *const kMonitorOffStatus = "Network Monitor off";

struct SenderColumnDef {
	const char *header;
	const char *unit;
};

struct ReceiverColumnDef {
	const char *header;
	const char *unit;
};

std::string formatFixed2(double value)
{
	std::ostringstream out;
	out << std::fixed << std::setprecision(2) << value;
	return out.str();
}

// Format a 0.0-1.0 fraction as a percentage with 2 decimals, e.g. 0.0432 -> "4.32".
// Rounding to an integer first keeps tiny negative values from showing as "-0.00".
std::string formatPercent(double fraction)
{
	return formatFixed2(std::llround(fraction * 10000.0) / 100.0);
}

// "N/A" when the value was never determined, so that it cannot be taken for a "No".
const char *yesNoOrNA(bool applicable, bool value)
{
	if (!applicable)
		return "N/A";
	return value ? "Yes" : "No";
}

std::string formatRounded(double value)
{
	return std::to_string(std::lround(value));
}

std::string formatBps(double bps)
{
	std::ostringstream out;

	if (bps >= 1e9) {
		out << std::fixed << std::setprecision(2) << (bps / 1e9) << " Gbps";
	} else if (bps >= 1e6) {
		out << std::fixed << std::setprecision(2) << (bps / 1e6) << " Mbps";
	} else if (bps >= 1e3) {
		out << std::fixed << std::setprecision(2) << (bps / 1e3) << " Kbps";
	} else {
		out << std::fixed << std::setprecision(0) << bps << " bps";
	}

	return out.str();
}

template<size_t N>
std::array<std::size_t, N> computeReceiverWidths(const std::array<ReceiverColumnDef, N> &columns,
						 const NetworkMonitor::ReceiverInfoMap &receivers)
{
	std::array<std::size_t, N> widths = {};
	for (std::size_t i = 0; i < N; ++i) {
		widths[i] = std::max<std::size_t>(std::strlen(columns[i].header), std::strlen(columns[i].unit));
	}

	for (const auto &pair : receivers) {
		const auto &snapshot = pair.second->getReportSnapshot();
		const std::array<std::string, N> values = {{
			pair.second->get_ndi_name(),
			snapshot.obs_source_name,
			std::to_string(snapshot.video_frames_dropped),
			std::to_string(snapshot.video_queue_size),
			snapshot.format_description,
			formatFixed2(snapshot.osFPS),
			formatFixed2(snapshot.tsFPS),
			formatPercent(snapshot.deficit_fps),
			formatFixed2(snapshot.jitter_ratio),
			formatPercent(snapshot.budget_used_per_frame_capture),
			formatPercent(snapshot.max_capture_pct),
			formatPercent(snapshot.budget_used_per_frame_processing),
			formatPercent(snapshot.max_process_pct),
			formatRounded(snapshot.osSPS),
			formatPercent(snapshot.deficit_sps),
			format_av_drift_ms_per_hour(snapshot),
		}};
		for (std::size_t i = 0; i < N; ++i)
			widths[i] = std::max<std::size_t>(widths[i], values[i].size());
	}

	return widths;
}

template<size_t N>
std::array<std::size_t, N> computeSenderWidths(const std::array<SenderColumnDef, N> &columns,
					       const NetworkMonitor::SenderInfoMap &senders)
{
	std::array<std::size_t, N> widths = {};
	for (std::size_t i = 0; i < N; ++i) {
		widths[i] = std::max<std::size_t>(std::strlen(columns[i].header), std::strlen(columns[i].unit));
	}

	for (const auto &pair : senders) {
		const auto &snapshot = pair.second->getReportSnapshot();
		const std::array<std::string, N> values = {{
			pair.second->get_ndi_name(),
			snapshot.format_description,
			std::to_string(snapshot.receivers),
			snapshot.discoverable ? "Yes" : "No",
			formatFixed2(snapshot.osFPS),
			formatFixed2(snapshot.tsFPS),
			formatPercent(snapshot.deficit_fps),
			formatPercent(snapshot.deficit_sps),
			formatFixed2(snapshot.jitter_ratio),
			formatPercent(snapshot.budget_used_per_frame_blocking),
			formatPercent(snapshot.max_send_block_pct),
			formatPercent(snapshot.budget_used_per_frame_processing),
			formatPercent(snapshot.max_process_pct),
			std::to_string(snapshot.receiver_changes),
			std::to_string(snapshot.discoverable_changes),
		}};
		for (std::size_t i = 0; i < N; ++i)
			widths[i] = std::max<std::size_t>(widths[i], values[i].size());
	}

	return widths;
}

template<size_t N>
void appendReceiverSeparator(std::ostringstream &out, const std::array<std::size_t, N> &widths, char fill)
{
	out << '+';
	for (std::size_t i = 0; i < N; ++i) {
		out << std::string(widths[i] + 2, fill) << '+';
	}
	out << '\n';
}

template<size_t N>
void appendReceiverRow(std::ostringstream &out, const std::array<std::string, N> &values,
		       const std::array<std::size_t, N> &widths)
{
	out << '|';
	for (std::size_t i = 0; i < N; ++i) {
		out << ' ' << std::left << std::setw(static_cast<int>(widths[i])) << values[i] << ' ' << '|';
	}
	out << '\n';
}
} // namespace

NetworkMonitor::NetworkMonitor() : m_checkInterval(std::chrono::milliseconds(1000))
{
	// The background monitor thread is not started here; it only runs while
	// monitoring is enabled (see setEnabled()).
	m_senders.clear();
	NDIlib_find_create_t find_desc = {0};
	find_desc.show_local_sources = true;
	find_desc.p_groups = NULL;
	m_ndi_find = nullptr;
	if (ndiLib)
		m_ndi_find = ndiLib->find_create_v2(&find_desc);
	m_network_report = DiagnoseNdiNetwork();
}

NetworkMonitor::~NetworkMonitor()
{
	// Stop the monitor thread (if running) before tearing anything down.
	setEnabled(false);

	if (ndiLib)
		ndiLib->find_destroy(m_ndi_find);
}

void NetworkMonitor::setEnabled(bool enabled)
{
	std::lock_guard<std::mutex> state_lock(m_state_mutex);

	if (enabled == m_enabled.load())
		return;

	if (enabled) {
		// Start from clean counters so stale data from before monitoring was
		// switched off doesn't skew the first report.
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			for (const auto &pair : m_senders)
				pair.second->reset_stats();
			for (const auto &pair : m_receivers)
				pair.second->reset_stats();
		}
		m_running.store(true);
		m_enabled.store(true);
		m_thread = std::thread(&NetworkMonitor::monitorLoop, this);
	} else {
		// Stop the capture functions first, then wake the monitor thread
		// immediately and wait for it to exit cleanly. m_running changes under
		// m_mutex so that a thread about to sleep cannot miss it, but the lock must
		// not be held for the join: the thread takes it while waking.
		m_enabled.store(false);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_running.store(false);
		}
		m_cv.notify_all();
		if (m_thread.joinable())
			m_thread.join();
	}
}

std::vector<std::string> NetworkMonitor::getNDISourceList()
{
	if (!m_enabled.load())
		updateNDISourceList(false);

	std::lock_guard<std::mutex> lock(m_list_mutex);
	return m_ndi_source_list;
}

std::vector<std::string> NetworkMonitor::getCachedNDISourceList() const
{
	std::lock_guard<std::mutex> lock(m_list_mutex);
	return m_ndi_source_list;
}

SenderInfo *NetworkMonitor::registerSender(NDIlib_send_instance_t sender, std::string tag)
{
	if (sender == nullptr) {
		return nullptr;
	}

	SenderInfo *sender_info = nullptr;

	{
		std::lock_guard<std::mutex> lock(m_mutex);

		auto it = m_senders.find(sender);
		if (it == m_senders.end()) {
			auto sp = std::make_shared<SenderInfo>(sender);
			sp->set_tag(tag);
			getCurrentSenderInfo(sender, sp.get());

			m_senders[sender] = sp;
			sender_info = sp.get();
		} else {
			// Sender already registered, return existing info.
			sender_info = it->second.get();
		}
	}

	// Wake the monitor thread so it can react to the change right away.
	m_cv.notify_all();
	return sender_info;
}

void NetworkMonitor::unregisterSender(NDIlib_send_instance_t sender)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_senders.find(sender);
		if (it != m_senders.end()) {
			m_senders.erase(it);
		}
	}
	m_cv.notify_all();
}

SenderInfo *NetworkMonitor::getSenderInfo(NDIlib_send_instance_t sender) const
{
	std::lock_guard<std::mutex> lock(m_mutex);

	if (sender == nullptr) {
		return nullptr;
	}

	auto it = m_senders.find(sender);
	if (it != m_senders.end()) {
		return it->second.get();
	}

	return nullptr;
}

SenderInfo *NetworkMonitor::getSenderInfo(std::string tag) const
{
	std::lock_guard<std::mutex> lock(m_mutex);

	if (tag.empty()) {
		return nullptr;
	}

	for (const auto &pair : m_senders) {
		if (pair.second->get_tag() == tag) {
			return pair.second.get();
		}
	}

	return nullptr;
}

std::string NetworkMonitor::getSenderStatus(SenderInfo *senderInfo) const
{
	std::lock_guard<std::mutex> lock(m_mutex);

	if (!m_enabled.load()) {
		return kMonitorOffStatus;
	}

	if (!senderInfo) {
		return SenderInfo::get_missing_sender_status();
	}

	for (const auto &pair : m_senders) {
		if (pair.second.get() == senderInfo) {
			return pair.second->get_brief_sender_status();
		}
	}

	return SenderInfo::get_missing_sender_status();
}

std::string NetworkMonitor::getReceiverStatus(ReceiverInfo *receiverInfo) const
{
	std::lock_guard<std::mutex> lock(m_mutex);

	if (!m_enabled.load()) {
		return kMonitorOffStatus;
	}

	if (!receiverInfo) {
		return ReceiverInfo::get_missing_receiver_status();
	}

	for (const auto &pair : m_receivers) {
		if (pair.second.get() == receiverInfo) {
			return pair.second->get_brief_receiver_status();
		}
	}

	return ReceiverInfo::get_missing_receiver_status();
}

std::string getFormattedReceiverReport(const NetworkMonitor::ReceiverInfoMap &m_receivers)
{
	static const std::array<ReceiverColumnDef, 16> kColumns = {{
		{"NDI Name", ""},
		{"OBS Source Name", ""},
		{"Dropped", "frames"},
		{"Queued", "frames"},
		{"Format", ""},
		{"FPS", "fps"},
		{"TS FPS", "fps"},
		{"FPS Deficit %", "%"},
		{"Jitter Ratio", "ratio"},
		{"Capture %", "%"},
		{"Max Capture %", "%"},
		{"Process %", "%"},
		{"Max Process %", "%"},
		{"SPS", "sps"},
		{"SPS Deficit %", "%"},
		{"Drift ms/hr", "ms/hr"},
	}};

	std::ostringstream out;
	const auto widths = computeReceiverWidths(kColumns, m_receivers);

	std::array<std::string, kColumns.size()> headers = {};
	for (std::size_t i = 0; i < kColumns.size(); ++i) {
		headers[i] = kColumns[i].header;
	}

	out << "NDI Receiver Report\n";
	appendReceiverSeparator(out, widths, '-');
	appendReceiverRow(out, headers, widths);
	appendReceiverSeparator(out, widths, '=');

	// m_receivers is keyed by obs_source_t*, so iterating it directly has
	// no meaningful order - sort by NDI name for a stable, readable report.
	std::vector<std::shared_ptr<ReceiverInfo>> sortedReceivers;
	sortedReceivers.reserve(m_receivers.size());
	for (const auto &pair : m_receivers) {
		if (pair.second)
			sortedReceivers.push_back(pair.second);
	}
	std::sort(sortedReceivers.begin(), sortedReceivers.end(),
		  [](const auto &a, const auto &b) { return a->get_ndi_name() < b->get_ndi_name(); });

	for (const auto &receiver : sortedReceivers) {
		const auto snapshot = receiver->getReportSnapshot();
		const std::array<std::string, 16> values = {{
			receiver->get_ndi_name(),
			snapshot.obs_source_name,
			std::to_string(snapshot.video_frames_dropped),
			std::to_string(snapshot.video_queue_size),
			snapshot.format_description,
			formatFixed2(snapshot.osFPS),
			formatFixed2(snapshot.tsFPS),
			formatPercent(snapshot.deficit_fps),
			formatFixed2(snapshot.jitter_ratio),
			formatPercent(snapshot.budget_used_per_frame_capture),
			formatPercent(snapshot.max_capture_pct),
			formatPercent(snapshot.budget_used_per_frame_processing),
			formatPercent(snapshot.max_process_pct),
			formatRounded(snapshot.osSPS),
			formatPercent(snapshot.deficit_sps),
			format_av_drift_ms_per_hour(snapshot),
		}};
		appendReceiverRow(out, values, widths);
	}
	appendReceiverSeparator(out, widths, '-');
	return out.str();
}

std::string getFormattedSenderReport(const NetworkMonitor::SenderInfoMap &m_senders)
{
	static const std::array<SenderColumnDef, 15> kColumns = {{
		{"NDI name", ""},
		{"Format", ""},
		{"Recvrs", ""},
		{"Disc?", ""},
		{"FPS", "fps"},
		{"TS FPS", "fps"},
		{"FPS Deficit %", "%"},
		{"SPS Deficit %", "%"},
		{"Jitter Ratio", "ratio"},
		{"Send Block %", "%"},
		{"Max Send Block %", "%"},
		{"Processing %", "%"},
		{"Max Processing %", "%"},
		{"Recvr Changes", ""},
		{"Disc Changes", ""},
	}};

	std::ostringstream out;
	const auto widths = computeSenderWidths(kColumns, m_senders);

	std::array<std::string, kColumns.size()> headers = {};
	for (std::size_t i = 0; i < kColumns.size(); ++i) {
		headers[i] = kColumns[i].header;
	}

	out << "NDI Sender Report\n";
	appendReceiverSeparator(out, widths, '-');
	appendReceiverRow(out, headers, widths);
	appendReceiverSeparator(out, widths, '=');

	// m_senders is keyed by NDIlib_send_instance_t, so iterating it directly
	// has no meaningful order - sort by NDI name for a stable, readable report.
	std::vector<std::shared_ptr<SenderInfo>> sortedSenders;
	sortedSenders.reserve(m_senders.size());
	for (const auto &pair : m_senders) {
		if (pair.second)
			sortedSenders.push_back(pair.second);
	}
	std::sort(sortedSenders.begin(), sortedSenders.end(),
		  [](const auto &a, const auto &b) { return a->get_ndi_name() < b->get_ndi_name(); });

	for (const auto &sender : sortedSenders) {
		const auto snapshot = sender->getReportSnapshot();
		const std::array<std::string, 15> values = {{
			sender->get_ndi_name(),
			snapshot.format_description,
			std::to_string(snapshot.receivers),
			snapshot.discoverable ? "Yes" : "No",
			formatFixed2(snapshot.osFPS),
			formatFixed2(snapshot.tsFPS),
			formatPercent(snapshot.deficit_fps),
			formatPercent(snapshot.deficit_sps),
			formatFixed2(snapshot.jitter_ratio),
			formatPercent(snapshot.budget_used_per_frame_blocking),
			formatPercent(snapshot.max_send_block_pct),
			formatPercent(snapshot.budget_used_per_frame_processing),
			formatPercent(snapshot.max_process_pct),
			std::to_string(snapshot.receiver_changes),
			std::to_string(snapshot.discoverable_changes),
		}};
		appendReceiverRow(out, values, widths);
	}
	appendReceiverSeparator(out, widths, '-');
	return out.str();
}

void dumpSenderReportToLog(const std::vector<std::pair<std::string, NDISenderStats>> &senders)
{
	const char reportHeader[] = "NDI Sender Report";
	obs_log(LOG_INFO, "%s ----------------------------------------", reportHeader);
	for (const auto &[ndi_name, snapshot] : senders) {
		obs_log(LOG_INFO, "%s '%s' Format: %s", reportHeader, ndi_name.c_str(),
			snapshot.format_description.c_str());
		obs_log(LOG_INFO, "%s '%s' Receivers: %zu", reportHeader, ndi_name.c_str(), snapshot.receivers);
		obs_log(LOG_INFO, "%s '%s' Disc?: %s", reportHeader, ndi_name.c_str(),
			snapshot.discoverable ? "Yes" : "No");
		obs_log(LOG_INFO, "%s '%s' FPS: %.2f fps", reportHeader, ndi_name.c_str(), snapshot.osFPS);
		obs_log(LOG_INFO, "%s '%s' TS FPS: %.2f fps", reportHeader, ndi_name.c_str(), snapshot.tsFPS);
		obs_log(LOG_INFO, "%s '%s' FPS Deficit %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.deficit_fps).c_str());
		obs_log(LOG_INFO, "%s '%s' SPS Deficit %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.deficit_sps).c_str());
		obs_log(LOG_INFO, "%s '%s' Jitter Ratio: %.2f", reportHeader, ndi_name.c_str(), snapshot.jitter_ratio);
		obs_log(LOG_INFO, "%s '%s' Send Block %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.budget_used_per_frame_blocking).c_str());
		obs_log(LOG_INFO, "%s '%s' Max Send Block %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.max_send_block_pct).c_str());
		obs_log(LOG_INFO, "%s '%s' Processing %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.budget_used_per_frame_processing).c_str());
		obs_log(LOG_INFO, "%s '%s' Max Processing %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.max_process_pct).c_str());
		obs_log(LOG_INFO, "%s '%s' Recvr Changes: %zu", reportHeader, ndi_name.c_str(),
			snapshot.receiver_changes);
		obs_log(LOG_INFO, "%s '%s' Disc Changes: %zu", reportHeader, ndi_name.c_str(),
			snapshot.discoverable_changes);
	}
}

void dumpAdapterReportToLog(const NdiNetworkReport &m_network_report)
{
	const char reportHeader[] = "NDI Adapter Report";
	obs_log(LOG_INFO, "%s ----------------------------------------", reportHeader);
	obs_log(LOG_INFO, "%s mDNS bind OK: %s", reportHeader, m_network_report.mdnsSocketBindOk ? "Yes" : "No");
	obs_log(LOG_INFO, "%s mDNS port not in use: %s", reportHeader, !m_network_report.mdnsPortInUse ? "Yes" : "No");
	obs_log(LOG_INFO, "%s Avahi Running: %s", reportHeader,
		AvahiStatusToString(m_network_report.avahiStatus).c_str());

	for (const auto &adapter : m_network_report.adapters) {
		std::string adapterName = adapter.friendlyName.empty() ? adapter.description : adapter.friendlyName;
		obs_log(LOG_INFO, "%s '%s' NDI: %s", reportHeader, adapterName.c_str(),
			adapter.ndiCandidate ? "Yes" : "No");
		obs_log(LOG_INFO, "%s '%s' Description: %s", reportHeader, adapterName.c_str(),
			adapter.description.c_str());
		obs_log(LOG_INFO, "%s '%s' IPv4 Address: %s", reportHeader, adapterName.c_str(),
			adapter.ipv4Address.c_str());
		obs_log(LOG_INFO, "%s '%s' Subnet Mask: %s", reportHeader, adapterName.c_str(),
			adapter.subnetMask.c_str());
		obs_log(LOG_INFO, "%s '%s' Up: %s", reportHeader, adapterName.c_str(), adapter.isUp ? "Yes" : "No");
		obs_log(LOG_INFO, "%s '%s' Multi: %s", reportHeader, adapterName.c_str(),
			adapter.supportsMulticast ? "Yes" : "No");
		// TestMdns() only tries to join on these adapters, and the round trip is only
		// tried once joined.
		const bool joinTested = adapter.isUp && adapter.supportsMulticast && !adapter.looksVirtual;
		obs_log(LOG_INFO, "%s '%s' Multicast Join: %s", reportHeader, adapterName.c_str(),
			yesNoOrNA(joinTested, adapter.multicastJoinOk));
		obs_log(LOG_INFO, "%s '%s' Multicast Round Trip: %s", reportHeader, adapterName.c_str(),
			yesNoOrNA(adapter.multicastJoinOk, adapter.multicastRoundTripOk));
		obs_log(LOG_INFO, "%s '%s' Virt: %s", reportHeader, adapterName.c_str(),
			adapter.looksVirtual ? "Yes" : "No");
		obs_log(LOG_INFO, "%s '%s' Network Category: %s", reportHeader, adapterName.c_str(),
			NetworkCategoryToString(adapter.networkCategory).c_str());
		obs_log(LOG_INFO, "%s '%s' Firewall Enabled: %s", reportHeader, adapterName.c_str(),
			yesNoOrNA(adapter.networkCategory != NdiNetworkCategory::Unknown, adapter.firewallEnabled));
		obs_log(LOG_INFO, "%s '%s' mDNS Port Open: %s", reportHeader, adapterName.c_str(),
			FirewallPortAccessToString(adapter.mdnsPortOpen).c_str());
		obs_log(LOG_INFO, "%s '%s' NDI Ports Open: %s", reportHeader, adapterName.c_str(),
			FirewallPortAccessToString(adapter.ndiPortsOpen).c_str());
		obs_log(LOG_INFO, "%s '%s' F&P Sharing: %s", reportHeader, adapterName.c_str(),
			FirewallPortAccessToString(adapter.filePrinterSharing).c_str());
		obs_log(LOG_INFO, "%s '%s' Type: %lu (%s)", reportHeader, adapterName.c_str(),
			static_cast<unsigned long>(adapter.ifType), IfTypeToString(adapter.ifType).c_str());
		obs_log(LOG_INFO, "%s '%s' In: %s", reportHeader, adapterName.c_str(),
			formatBps(adapter.inBps).c_str());
		obs_log(LOG_INFO, "%s '%s' Out: %s", reportHeader, adapterName.c_str(),
			formatBps(adapter.outBps).c_str());
		obs_log(LOG_INFO, "%s '%s' Rx Speed: %s", reportHeader, adapterName.c_str(),
			formatBps(adapter.receiveSpeed).c_str());
		obs_log(LOG_INFO, "%s '%s' Tx Speed: %s", reportHeader, adapterName.c_str(),
			formatBps(adapter.transmitSpeed).c_str());
	}
}

void dumpReceiverReportToLog(const std::vector<std::pair<std::string, NDIReceiverStats>> &receivers)
{
	const char reportHeader[] = "NDI Receiver Report";
	obs_log(LOG_INFO, "%s ----------------------------------------", reportHeader);
	for (const auto &[ndi_name, snapshot] : receivers) {
		obs_log(LOG_INFO, "%s '%s' OBS Source Name: %s", reportHeader, ndi_name.c_str(),
			snapshot.obs_source_name.c_str());
		obs_log(LOG_INFO, "%s '%s' Dropped frames: %zu", reportHeader, ndi_name.c_str(),
			snapshot.video_frames_dropped);
		obs_log(LOG_INFO, "%s '%s' Queued frames: %zu", reportHeader, ndi_name.c_str(),
			snapshot.video_queue_size);
		obs_log(LOG_INFO, "%s '%s' Format: %s", reportHeader, ndi_name.c_str(),
			snapshot.format_description.c_str());
		obs_log(LOG_INFO, "%s '%s' FPS: %.2f fps", reportHeader, ndi_name.c_str(), snapshot.osFPS);
		obs_log(LOG_INFO, "%s '%s' TS FPS: %.2f fps", reportHeader, ndi_name.c_str(), snapshot.tsFPS);
		obs_log(LOG_INFO, "%s '%s' FPS Deficit %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.deficit_fps).c_str());
		obs_log(LOG_INFO, "%s '%s' Jitter Ratio: %.2f", reportHeader, ndi_name.c_str(), snapshot.jitter_ratio);
		obs_log(LOG_INFO, "%s '%s' Capture %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.budget_used_per_frame_capture).c_str());
		obs_log(LOG_INFO, "%s '%s' Max Capture %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.max_capture_pct).c_str());
		obs_log(LOG_INFO, "%s '%s' Process %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.budget_used_per_frame_processing).c_str());
		obs_log(LOG_INFO, "%s '%s' Max Process %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.max_process_pct).c_str());
		obs_log(LOG_INFO, "%s '%s' SPS: %ld", reportHeader, ndi_name.c_str(), std::lround(snapshot.osSPS));
		obs_log(LOG_INFO, "%s '%s' SPS Deficit %%: %s", reportHeader, ndi_name.c_str(),
			formatPercent(snapshot.deficit_sps).c_str());
		obs_log(LOG_INFO, "%s '%s' Drift ms/hr: %s", reportHeader, ndi_name.c_str(),
			format_av_drift_ms_per_hour(snapshot).c_str());
	}
}

std::string NetworkMonitor::getFormattedReceiverReport() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return ::getFormattedReceiverReport(m_receivers);
}

std::string NetworkMonitor::getFormattedSenderReport() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return ::getFormattedSenderReport(m_senders);
}
ReceiverInfo *NetworkMonitor::registerReceiver(obs_source_t *ndi_source)
{
	if (ndi_source == nullptr) {
		return nullptr;
	}

	ReceiverInfo *receiver_info = nullptr;

	{
		std::lock_guard<std::mutex> lock(m_mutex);

		auto it = m_receivers.find(ndi_source);
		if (it == m_receivers.end()) {
			auto sp = std::make_shared<ReceiverInfo>(ndi_source);
			getCurrentReceiverInfo(ndi_source, sp.get());

			m_receivers[ndi_source] = sp;
			receiver_info = sp.get();
		} else {
			// Receiver already registered, return existing info.
			receiver_info = it->second.get();
		}
	}

	// Wake the monitor thread so it can react to the change right away.
	m_cv.notify_all();
	return receiver_info;
}

void NetworkMonitor::setReceiver(obs_source_t *ndi_source, NDIlib_recv_instance_t ndi_receiver)
{
	if (ndi_source == nullptr) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_receivers.find(ndi_source);
		if (it != m_receivers.end()) {
			it->second->set_receiver(ndi_receiver);
		}
	}
}

void NetworkMonitor::unregisterReceiver(obs_source_t *ndi_source)
{
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_receivers.find(ndi_source);
		if (it != m_receivers.end()) {
			m_receivers.erase(it);
		}
	}
	m_cv.notify_all();
}

void NetworkMonitor::setCheckInterval(std::chrono::milliseconds interval)
{
	m_checkInterval.store(interval);
}

void NetworkMonitor::getCurrentSenderInfo(NDIlib_send_instance_t sender, SenderInfo *senderInfo)
{
	if (senderInfo == nullptr || !m_enabled.load()) {
		return;
	}

	if (sender) {
		senderInfo->calculate_stats();
	}
}

void NetworkMonitor::getCurrentReceiverInfo(obs_source_t *ndi_source, ReceiverInfo *receiverInfo)
{
	if (receiverInfo == nullptr || !m_enabled.load()) {
		return;
	}

	if (ndi_source) {
		receiverInfo->calculate_stats();
	}
}
void NetworkMonitor::monitorLoop()
{
	while (m_running.load()) {

		// Switching monitoring off waits for this thread, so a pass is given up
		// between its slow steps rather than finished.
		updateNDISourceList();
		if (!m_running.load())
			break;

		updateNetworkReport(); // modifies m_network_report.adapters
		if (!m_running.load())
			break;

		notifyNetworkChange(); // Notify the UI that the network report has changed, so it can update the table view.

		StatusMap oldStatusMap, newStatusMap;
		oldStatusMap.clear();
		newStatusMap.clear();

		// Capture the existing status for each sender and update the current status. Only look at the brief status string,
		// which is a summary of the sender's state seen in properties.
		// This is done while holding the lock to ensure no changes occur to the sender list during this operation.
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			for (const auto &sender : m_senders) {
				oldStatusMap[sender.first] = sender.second->get_brief_sender_status();
				getCurrentSenderInfo(sender.first, sender.second.get());
				newStatusMap[sender.first] = sender.second->get_brief_sender_status();
			}
		}

		// Notify any registered ChangeNotifier objects for senders that have changed status.
		onSenderChanged(oldStatusMap, newStatusMap);

		notifySenderChange(); // Notify the UI that the sender list has changed, so it can update the table view.

		oldStatusMap.clear();
		newStatusMap.clear();

		// Capture the existing status for each receiver and update the current status. Only look at the brief status string,
		// which is a summary of the receiver's state seen in properties.
		// This is done while holding the lock to ensure no changes occur to the receiver list during this operation.
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			for (const auto &receiver : m_receivers) {
				oldStatusMap[receiver.first] = receiver.second->get_brief_receiver_status();
				getCurrentReceiverInfo(receiver.first, receiver.second.get());
				newStatusMap[receiver.first] = receiver.second->get_brief_receiver_status();
			}
		}

		// Notify any registered ChangeNotifier objects for receivers that have changed status.
		onReceiverChanged(oldStatusMap, newStatusMap);

		notifyReceiverChange(); // Notify the UI that the receiver list has changed so it can update the table widget.

		// Sleep for the configured interval, but wake early if the
		// sender list changes or shutdown is requested.
		std::unique_lock<std::mutex> lock(m_mutex);
		m_cv.wait_for(lock, m_checkInterval.load(), [this]() { return !m_running.load(); });
	}
}

void NetworkMonitor::onSenderChanged(StatusMap before, StatusMap now)
{
	bool changed = false;

	for (const auto &pair : before) {
		const NDIlib_send_instance_t &key = (NDIlib_send_instance_t)pair.first;
		bool should_notify = false;

		// Decide whether this key changed according to the maps
		auto it_now = now.find(key);
		if (it_now == now.end()) {
			should_notify = true;
		} else if (it_now->second != pair.second) {
			should_notify = true;
		}

		if (!should_notify)
			continue;

		// Safely grab the shared_ptr while holding the lock, then call notify_change without the lock
		std::shared_ptr<SenderInfo> sptr;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_senders.find(key);
			if (it != m_senders.end())
				sptr = it->second;
		}

		if (sptr) {
			sptr->notify_change();
			changed = true;
		}
	}
}

void NetworkMonitor::onReceiverChanged(StatusMap before, StatusMap now)
{
	bool changed = false;

	for (const auto &pair : before) {
		obs_source_t *key = (obs_source_t *)pair.first;
		bool should_notify = false;

		// Decide whether this key changed according to the maps
		auto it_now = now.find((void *)key);
		if (it_now == now.end()) {
			should_notify = true;
		} else if (it_now->second != pair.second) {
			should_notify = true;
		}

		if (!should_notify)
			continue;

		// Safely grab the shared_ptr while holding the lock, then call notify_change without the lock
		std::shared_ptr<ReceiverInfo> sptr;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			auto it = m_receivers.find(key);
			if (it != m_receivers.end())
				sptr = it->second;
		}

		if (sptr) {
			sptr->notify_change();
			changed = true;
		}
	}
}
void NetworkMonitor::updateNetworkReport()
{
	NdiNetworkReport new_report = DiagnoseNdiNetwork();

	// Everything is taken from the new report, except what the bandwidth is worked out
	// from: the counters of the last pass. They belong to the adapter, so it does not
	// matter which of its addresses they are found under. No lock is needed to read the
	// old report, as only this thread changes it.
	for (auto &adapter : new_report.adapters) {
		auto it = std::find_if(m_network_report.adapters.begin(), m_network_report.adapters.end(),
				       [&adapter](const NdiAdapterInfo &existing_adapter) {
					       return existing_adapter.luid.Value == adapter.luid.Value;
				       });
		if (it != m_network_report.adapters.end()) {
			adapter.lastSample = it->lastSample;
			adapter.receiveSpeed = it->receiveSpeed;
			adapter.transmitSpeed = it->transmitSpeed;
		}
	}
	UpdateNicbps(new_report.adapters);

	std::lock_guard<std::mutex> lock(m_report_mutex);
	std::swap(m_network_report, new_report);
}

bool NetworkMonitor::waitForNDISources()
{
	// Up to 1s, in slices: switching monitoring off has to wait for this, and the
	// finder is let go in between for a caller that refreshes the list itself.
	constexpr int kSlices = 10;
	constexpr uint32_t kSliceMs = 100;
	for (int i = 0; i < kSlices && m_running.load(); ++i) {
		std::lock_guard<std::mutex> lock(m_find_mutex);
		if (ndiLib->find_wait_for_sources(m_ndi_find, kSliceMs))
			break;
	}
	return m_running.load();
}

std::vector<std::string> NetworkMonitor::findNDISources()
{
	// The names are copied while the lock is held; the SDK only guarantees the
	// returned array until the next find call, which any thread may make.
	std::lock_guard<std::mutex> lock(m_find_mutex);
	uint32_t n_sources = 0;
	const NDIlib_source_t *sources = ndiLib->find_get_current_sources(m_ndi_find, &n_sources);
	std::vector<std::string> names;
	names.reserve(n_sources);
	for (uint32_t i = 0; i < n_sources; ++i)
		names.push_back(std::string(sources[i].p_ndi_name ? sources[i].p_ndi_name : ""));
	return names;
}

void NetworkMonitor::updateNDISourceList(bool wait)
{
	// Safety check to avoid crash if the Lib is not loaded.
	if (!ndiLib || !m_ndi_find) {
		return;
	}

	// While waiting, go on for as long as more sources keep turning up.
	std::vector<std::string> newList;
	size_t last_n_sources = 0;
	do {
		last_n_sources = newList.size();
		if (wait && !waitForNDISources())
			return;
		newList = findNDISources();
	} while (wait && newList.size() > last_n_sources);

	std::vector<std::string> oldList;
	{
		std::lock_guard<std::mutex> lock(m_list_mutex);
		oldList = m_ndi_source_list;
	}

	// Sort the newly discovered list and compare element-wise with the stored list
	bool listChanged = false;

	std::sort(newList.begin(), newList.end());

	if (newList.size() != oldList.size()) {
		listChanged = true;
	} else {
		for (size_t i = 0; i < newList.size(); ++i) {
			if (newList[i] != oldList[i]) {
				listChanged = true;
				break;
			}
		}
	}

	if (listChanged) {
		std::lock_guard<std::mutex> lock(m_list_mutex);
		m_ndi_source_list = newList;
		// The no-wait path runs on callers building property lists; notifying from
		// there would re-enter them, so only the monitor thread announces changes.
		if (wait)
			emit ConfigNotifier::instance() -> configChanged();
	}
}

std::string NetworkMonitor::get_fourcc_string(NDIlib_FourCC_video_type_e fourcc)
{
	if (fourcc == NDIlib_FourCC_video_type_max)
		return "None";
	uint32_t v = static_cast<uint32_t>(fourcc);
	char ch[5];
	ch[0] = static_cast<char>(v & 0xFF);
	ch[1] = static_cast<char>((v >> 8) & 0xFF);
	ch[2] = static_cast<char>((v >> 16) & 0xFF);
	ch[3] = static_cast<char>((v >> 24) & 0xFF);
	ch[4] = '\0';
	std::string fourccStr(ch);
	for (char &c : fourccStr) {
		unsigned char uc = static_cast<unsigned char>(c);
		if (uc < 32 || uc > 126)
			c = '.';
	}

	return fourccStr;
}

std::string NetworkMonitor::framerate_to_string(int frame_rate_N, int frame_rate_D)
{
	if (frame_rate_D > 0) {
		double fps = static_cast<double>(frame_rate_N) / static_cast<double>(frame_rate_D);
		double rounded = std::round(fps * 100.0) / 100.0;
		std::ostringstream ss;
		ss.setf(std::ios::fixed);
		ss << std::setprecision(2) << rounded;
		std::string s = ss.str();
		if (s.find('.') != std::string::npos) {
			while (!s.empty() && s.back() == '0')
				s.pop_back();
			if (!s.empty() && s.back() == '.')
				s.pop_back();
		}
		return s;
	} else {
		return "None";
	}
}

std::string NetworkMonitor::getFormatDescription(int xres, int yres, int frame_rate_D, int frame_rate_N,
						 NDIlib_FourCC_video_type_e fourcc)
{
	if (xres <= 0 || yres <= 0 || frame_rate_D <= 0 || frame_rate_N <= 0) {
		return "None";
	}
	std::string desc = std::to_string(xres) + "x" + std::to_string(yres);
	desc += "@" + framerate_to_string(frame_rate_N, frame_rate_D);
	desc += "[" + get_fourcc_string(fourcc) + "]";
	return desc;
}

void NetworkMonitor::dumpNetworkReportToLog() const
{
	// For programs that read the dump back from the log. Increase it when a line is
	// renamed or removed, or its value changes meaning; not when one is added.
	constexpr int kReportFormat = 1;
	obs_log(LOG_INFO, "NDI Network Monitor Report format: %d", kReportFormat);

	// These are copied under the lock: senders and receivers come and go on other
	// threads, and the monitor thread rewrites their statistics while holding it. They
	// are written without the lock, which the graphics thread can want.
	std::vector<std::pair<std::string, NDISenderStats>> senders;
	std::vector<std::pair<std::string, NDIReceiverStats>> receivers;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (const auto &pair : m_senders)
			senders.emplace_back(pair.second->get_ndi_name(), pair.second->getReportSnapshot());
		for (const auto &pair : m_receivers)
			receivers.emplace_back(pair.second->get_ndi_name(), pair.second->getReportSnapshot());
	}
	dumpSenderReportToLog(senders);
	dumpReceiverReportToLog(receivers);
	dumpAdapterReportToLog(getNetworkReport());
}

void set_network_monitor_enabled(bool enabled)
{
	network_monitor->setEnabled(enabled);
	// Not reloaded first: that would rewrite the output settings held in Config,
	// which the UI thread uses.
	Config::Current(false)->NetworkMonitorEnabled(enabled);

	// Nudge the live views (source/filter properties, Output settings) so
	// they show "Network Monitor off" / resume updating right away.
	for (const auto &sender : network_monitor->getAllSenderInfo())
		sender->notify_change();
	for (const auto &receiver : network_monitor->getAllReceiverInfo())
		receiver->notify_change();
	emit ConfigNotifier::instance() -> configChanged();
}

namespace {
// Held for the whole of a request, so that they go one at a time and
// network_monitor is not deleted under one. A request must not wait for the UI
// thread, which waits for this when the plugin unloads.
std::mutex s_websocket_mutex;
bool s_websocket_open = false;

void websocket_error(obs_data_t *response, const char *error, const char *message)
{
	obs_data_set_string(response, "error", error);
	obs_data_set_string(response, "message", message);
}

bool websocket_get_bool(obs_data_t *request, const char *name, bool &value)
{
	obs_data_item_t *item = request ? obs_data_item_byname(request, name) : nullptr;
	const bool found = item && obs_data_item_gettype(item) == OBS_DATA_BOOLEAN;
	if (found)
		value = obs_data_item_get_bool(item);
	obs_data_item_release(&item);
	return found;
}

void websocket_get_enabled(obs_data_t *, obs_data_t *response, void *)
{
	std::lock_guard<std::mutex> lock(s_websocket_mutex);
	if (!s_websocket_open) {
		websocket_error(response, "not_available", "The Network Monitor is not running");
		return;
	}
	obs_data_set_bool(response, "enabled", network_monitor->isEnabled());
}

void websocket_set_enabled(obs_data_t *request, obs_data_t *response, void *)
{
	std::lock_guard<std::mutex> lock(s_websocket_mutex);
	if (!s_websocket_open) {
		websocket_error(response, "not_available", "The Network Monitor is not running");
		return;
	}

	bool enabled = false;
	if (!websocket_get_bool(request, "enabled", enabled)) {
		websocket_error(response, "invalid_request", "'enabled' must be given, as true or false");
		return;
	}

	if (enabled != network_monitor->isEnabled()) {
		obs_log(LOG_INFO, "Network Monitor switched %s over obs-websocket", enabled ? "on" : "off");
		set_network_monitor_enabled(enabled);
	}
	obs_data_set_bool(response, "enabled", network_monitor->isEnabled());
}

void websocket_dump_to_log(obs_data_t *, obs_data_t *response, void *)
{
	std::lock_guard<std::mutex> lock(s_websocket_mutex);
	if (!s_websocket_open) {
		websocket_error(response, "not_available", "The Network Monitor is not running");
		return;
	}

	// As in the dialog, where the button is greyed out: there is nothing current to report.
	if (!network_monitor->isEnabled()) {
		websocket_error(response, "monitor_off", "The Network Monitor is off");
		return;
	}

	network_monitor->dumpNetworkReportToLog();
	// The NDI configuration is read by a widget, so that part is the UI thread's.
	obs_queue_task(OBS_TASK_UI, [](void *) { dump_ndi_config_to_log(); }, nullptr, false);
}
} // namespace

void network_monitor_register_websocket_requests()
{
	proc_handler_t *ph = obs_websocket::get_proc_handler();
	if (!ph) {
		obs_log(LOG_INFO, "obs-websocket is not available: no Network Monitor requests");
		return;
	}

	{
		std::lock_guard<std::mutex> lock(s_websocket_mutex);
		s_websocket_open = network_monitor != nullptr;
	}

	void *vendor = obs_websocket::register_vendor(ph, PLUGIN_NAME);
	if (!vendor ||
	    !obs_websocket::register_request(ph, vendor, "GetNetworkMonitorEnabled", websocket_get_enabled) ||
	    !obs_websocket::register_request(ph, vendor, "SetNetworkMonitorEnabled", websocket_set_enabled) ||
	    !obs_websocket::register_request(ph, vendor, "DumpNetworkMonitorToLog", websocket_dump_to_log))
		obs_log(LOG_WARNING, "Could not register the Network Monitor requests with obs-websocket");
}

void network_monitor_stop_websocket_requests()
{
	std::lock_guard<std::mutex> lock(s_websocket_mutex);
	s_websocket_open = false;
}

#!/usr/bin/env bash
# TEMPORARY, not for merging: runs test_tmp_filter_resize.py on macOS against
# the filter before and after the fix of PR #1583, 3 times each.
set -euo pipefail
cd "$(dirname "$0")/../.."

before=f78769f
after=31d99b3
out="$(mktemp -d)"

# The filter's source is swapped below, so it must hold nothing unsaved
if ! git diff --quiet HEAD -- src || [[ "$(git rev-parse HEAD)" != "$(git rev-parse "${after}")" ]]; then
	echo "Check out ${after} with no changes in src/ first" >&2
	exit 1
fi
trap 'git restore src/ndi-filter.cpp' EXIT

build() {
	echo "Building: $1"
	cmake --build build_macos --config RelWithDebInfo >"${out}/build-$1.log" 2>&1 ||
		{ tail -30 "${out}/build-$1.log"; exit 1; }
	ditto build_macos/rundir/RelWithDebInfo/distroav.plugin "${out}/$1/distroav.plugin"
}

cmake --preset macos-ci -DCMAKE_OSX_ARCHITECTURES="$(uname -m)"
build fixed
git restore --source="${before}" src/ndi-filter.cpp
build before
git restore src/ndi-filter.cpp

# macOS then unmaps large freed blocks at once, so a late read crashes
export MallocScribble=1 MallocLargeCache=0

touch "${out}/started"
for i in 1 2 3; do
	for version in before fixed; do
		log="${out}/${version}-${i}.log"
		DISTROAV_PLUGIN_BUNDLE="${out}/${version}/distroav.plugin" \
			scripts/run-integration-tests.sh -s -k test_tmp_filter_resize.py >"${log}" 2>&1 || true
		echo "run ${i} ${version}: $(tail -1 "${log}")"
	done
done

echo "OBS crash reports from these runs (can take a moment to appear):"
find ~/Library/Logs/DiagnosticReports -iname 'obs*' -newer "${out}/started" 2>/dev/null || true
echo "Logs: ${out}"

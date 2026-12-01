#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
# Run the integration suite in tests/integration against a built plugin.
#
#   DISTROAV_OBS_BINARY  the obs to run (default: obs on the PATH)
#   DISTROAV_PLUGIN_DIR  folder holding distroav.so and distroav/locale
#                        (default: a build_*/rundir/<config> of this checkout)
#   DISTROAV_IT_VENV     where to keep the virtualenv
#
# Arguments go to pytest. See tests/integration/README.md.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo="$(dirname "${here}")"
venv="${DISTROAV_IT_VENV:-${TMPDIR:-/tmp}/distroav-integration-venv}"

requirements="${repo}/tests/integration/requirements.txt"
imports="import pip, pytest, websockets, cyndilib, PIL"

# A virtualenv cut off while it was made has a python and nothing else
make_venv() {
	python3 -m venv --clear "${venv}"
}
if ! "${venv}/bin/python" -c "import pip" 2>/dev/null; then
	[[ -e "${venv}" ]] && echo "WARNING: the virtualenv at ${venv} is broken: making it again" >&2
	make_venv
fi
if ! "${venv}/bin/python" -m pip install --quiet -r "${requirements}"; then
	if "${venv}/bin/python" -c "${imports}" 2>/dev/null; then
		# Not able to reach the index, say: what is installed is what was asked for
		echo "WARNING: could not install the requirements; using those already installed" >&2
	else
		echo "WARNING: the requirements did not install into ${venv}: making it again" >&2
		make_venv
		"${venv}/bin/python" -m pip install --quiet -r "${requirements}"
	fi
fi

cd "${repo}"
exec "${venv}/bin/python" -m pytest tests/integration "$@"

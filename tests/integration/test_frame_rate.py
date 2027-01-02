# SPDX-License-Identifier: GPL-2.0-or-later
"""Covers the frame rate the outputs give to receivers: the exact fraction
that OBS is set to, as 59.94 is not 60000/1001.
"""

from fractions import Fraction

import pytest
from ndi_helpers import TestReceiver


@pytest.fixture
def set_frame_rate(obs_world):
    def parameter(name):
        return {"parameterCategory": "Video", "parameterName": name}

    names = ("FPSType", "FPSNum", "FPSDen")
    before = {n: obs_world.ws.call("GetProfileParameter", parameter(n))["parameterValue"] for n in names}

    def put(values):
        for name, value in values.items():
            obs_world.ws.call("SetProfileParameter", {**parameter(name), "parameterValue": value})
        obs_world.restart_obs()

    # Type 2 is a fraction
    yield lambda num, den: put({"FPSType": "2", "FPSNum": str(num), "FPSDen": str(den)})
    put(before)


def test_outputs_send_the_exact_frame_rate(obs_world, set_frame_rate):
    for num, den in ((24000, 1001), (30000, 1001), (60000, 1001), (25, 1)):
        set_frame_rate(num, den)
        for name in (obs_world.main_output_name, obs_world.preview_output_name):
            with TestReceiver(name) as rx:
                rx.connect(timeout=20)
                assert rx.frame_rate() == Fraction(num, den), name

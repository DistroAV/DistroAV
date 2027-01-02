# SPDX-License-Identifier: GPL-2.0-or-later
"""Covers a change of OBS's video settings while an output is stopped: OBS
frees the video the output was created with, so it has to take the new one.
"""

from ndi_helpers import TestReceiver

OUTPUT = "NDI Main Output"


def test_main_output_starts_at_the_new_size_after_the_video_settings_change(obs_world, output_on):
    ws = obs_world.ws
    before = ws.call("GetVideoSettings")
    ws.call("StopOutput", {"outputName": OUTPUT})
    try:
        for width, height in ((1280, 720), (640, 360)):
            size = {"baseWidth": width, "baseHeight": height, "outputWidth": width, "outputHeight": height}
            # Refused until the output has let go of the video
            obs_world.wait_for(lambda: ws.call("SetVideoSettings", size) is not None, timeout=10)

            ws.call("StartOutput", {"outputName": OUTPUT})
            with TestReceiver(obs_world.main_output_name) as rx:
                rx.connect(timeout=20)
                obs_world.wait_for(lambda: rx.dimensions() == (width, height), timeout=10)
            ws.call("StopOutput", {"outputName": OUTPUT})
    finally:
        obs_world.wait_for(lambda: ws.call("SetVideoSettings", before) is not None, timeout=10)

# SPDX-License-Identifier: GPL-2.0-or-later
"""TEMPORARY, not for merging: resizes a filtered 4K source while a receiver is
connected, to check that the filter does not free a frame that NDI is reading
(#1567, PR #1583).
"""

import time

from ndi_helpers import TestReceiver, dominant_channel, unique_name

GREEN = 0xFF00FF00
SIZES = ((3840, 2160), (3200, 1800))
SECONDS = 25


def test_resizing_a_filtered_source_keeps_the_stream(obs_world):
    name = unique_name("flt-resize")
    scene = obs_world.create_scene()
    source = obs_world.add_color_source(scene, GREEN)

    def resize(size):
        obs_world.ws.call("SetInputSettings", {"inputName": source,
                                               "inputSettings": {"width": size[0], "height": size[1]}})

    resize(SIZES[0])
    flt = obs_world.add_filter(source, "ndi_filter", ndi_filter_ndiname=name)
    obs_world.ws.call("SetCurrentProgramScene", {"sceneName": scene})

    with TestReceiver(name) as rx:
        # NDI reads the frames in the background only for a connected receiver
        rx.connect(timeout=20)
        count = 0
        deadline = time.time() + SECONDS
        while time.time() < deadline:
            count += 1
            resize(SIZES[count % 2])
            time.sleep(0.05)
        print(f"{count} resizes")

        # Each size must arrive, so the stream outlived the resizes
        for size in SIZES:
            resize(size)
            obs_world.wait_for(lambda: rx.dimensions() == size, timeout=15)
            rx.wait_for_color(lambda c: dominant_channel(c) == "g")

        obs_world.ws.call("RemoveSourceFilter", {"sourceName": source, "filterName": flt})
        obs_world.ws.call("GetVersion")

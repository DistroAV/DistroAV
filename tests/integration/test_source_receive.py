# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 Grant Likely <grant.likely@secretlab.ca>
"""Covers an NDI source in OBS receiving what a sender sends: that it
connects, and that what it shows is the sender's picture, at the sender's
size, following the sender when that changes.
"""

import time

from ndi_helpers import TestSender, unique_name


def is_green(color):
    r, g, b = color
    return g > 200 and r < 50 and b < 50


def is_blue(color):
    r, g, b = color
    return b > 200 and r < 50 and g < 50


def test_source_shows_the_sent_colour(obs_world):
    with TestSender(unique_name("rx-color")) as tx:
        tx.set_color((0, 255, 0))
        source = obs_world.add_ndi_source(obs_world.create_scene(), tx.ndi_name)
        obs_world.wait_for_color(source, is_green)


def test_source_has_the_sent_size(obs_world):
    with TestSender(unique_name("rx-size"), width=320, height=180) as tx:
        tx.set_color((0, 255, 0))
        source = obs_world.add_ndi_source(obs_world.create_scene(), tx.ndi_name)
        obs_world.wait_for_color(source, is_green)
        assert obs_world.source_screenshot(source).size == (320, 180)


def test_source_follows_the_sender_to_a_new_size_and_colour(obs_world):
    with TestSender(unique_name("rx-change"), width=320, height=180) as tx:
        tx.set_color((0, 255, 0))
        source = obs_world.add_ndi_source(obs_world.create_scene(), tx.ndi_name)
        obs_world.wait_for_color(source, is_green)

        tx.set_color((0, 0, 255))
        tx.set_resolution(640, 360)
        obs_world.wait_for(lambda: obs_world.source_screenshot(source).size == (640, 360), timeout=15)
        obs_world.wait_for_color(source, is_blue)


def test_source_switch_survives_another_settings_change(obs_world):
    """Another change right after a new source is picked must not cancel the
    switch (#1565), nor free the name the receiver is being made with (#1564).

    Each switch starts from a source without a connection, where the receiver
    thread looks for a change every 100 ms only. Whether the second change
    comes before the thread has seen the first depends on where in those 100 ms
    the switch lands, so the attempts step through them. The sender has another
    colour each time, so that a picture left from before does not count."""
    colours = [((0, 255, 0), is_green), ((0, 0, 255), is_blue)]
    with TestSender(unique_name("rx-switch")) as tx:
        tx.set_color((0, 0, 255))
        source = obs_world.add_ndi_source(obs_world.create_scene(), tx.ndi_name)
        obs_world.wait_for_color(source, is_blue)

        def change(**settings):
            obs_world.ws.call("SetInputSettings", {"inputName": source, "inputSettings": settings})

        for attempt in range(8):
            colour, is_colour = colours[attempt % 2]
            change(ndi_source_name="NOWHERE (none)")
            time.sleep(0.4 + 0.025 * (attempt % 4))
            tx.set_color(colour)
            change(ndi_source_name=tx.ndi_name)
            # More than one OBS frame, or OBS applies both changes as one
            time.sleep(0.045)
            change(ndi_behavior_timeout=attempt % 2)
            obs_world.wait_for_color(source, is_colour, timeout=10)

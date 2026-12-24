"""Userspace Python driver prototype for HOLTEK / FocalTech 2808:6652 (FT9362)."""

from .device import FT6652Device, FRAME_W, FRAME_H, FRAME_PIXELS, VID, PID

__all__ = ["FT6652Device", "FRAME_W", "FRAME_H", "FRAME_PIXELS", "VID", "PID"]

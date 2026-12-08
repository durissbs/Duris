#!/usr/bin/env python3
"""A guildhall built on a water room stays at the surface.

obj_to_room() sinks any non-floating object placed in a water room, which
hid the hall's door underwater and locked the guild out of its hall.
"""
from _paths import extract_function
import sys

body = extract_function("guildhall_rooms.c", "bool EntranceRoom::init()")
flag = body.find("SET_BIT(this->door->extra_flags, ITEM_FLOAT)")
place = body.find("obj_to_room(this->door")
if flag < 0 or place < 0 or flag > place:
    sys.exit("EntranceRoom::init() must mark the door ITEM_FLOAT before placing it")
print("guildhall door floats: ok")

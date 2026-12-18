#!/usr/bin/env python3
"""object_order_read.py: reads a sloperinaGZ object order log (sd:/sloperinaGZ/object-order/<map>_<date>_<time>.bin,
debug > advanced logs) and writes its tables and/or prints the records.

The file (src/features/debug/objectorder.cpp, the record layout there): a header (magic OORD, version 7: game revision, main base, the
frame it was started at, tick rate, the module's version, the map it started in), then 72-byte records oldest first,
an OO_K_END record at the end. Names are OO_K_STR records: `a` is the string's id, bytes 12..71 its text. (Version 1,
today's early test files, had a string table after a longer header; version 2 had the header and the older records:
read too.) An older combined log (before the trajectory physics split) also has LINK/STEP/CAND/TEST records; those
are read too, and trajectory_physics_read.py reads the separate TPHY logs.

Records: ARM, LOAD (map name), ACTOR_ADD / ACTOR_DEL (an actor first seen in the actor manager's walk order / gone,
with its Dynamic layout entry), ACTOR_PHIVE (the same actor's Phive layout entry from PreActor+0xC0), BODY_ADD /
BODY_DEL (a Havok body of either world; DEL carries its old world/index), OWNER (phive's per-body owner: class
vtable, actor pointer/name/InstanceId/state, owner+0x70 flags), BODY_META (body+0x50 flags, +0x58 id, +0x5C filter,
six bounds floats at +0x60..+0x74), MESH (an hknpMeshShape's triangle count and floor/wall/ceiling surface areas),
SCENE / SCENE_COMP (the current scene and every row of its component table),
SHAPE / SHAPE_INST (a body shape, and a compound shape's child instances in array order), SCMGR / TILE (the
StaticCompoundBodyMgr grid summary, built-in tile and 16 active embedded tile slots with coords/handle/loaded
resource), STR (a name), END (totals); old combined logs also carry LINK (a frame: position, velocity, facing), STEP (a physics
substep of Link's integrator: from, to, velocity), CAND (a broadphase candidate list chunk: up to 12 raw words in
query order; body index = word & 0xFFFFFF, bits 24+ a tag) and TEST (a collision test run: pair, swept or
query-entry, in call order). A contact is derived from STEP records: the velocity change between two substeps of one
frame (the effective normal is the change's direction, as trail.c's find_contacts does).

    python3 object_order_read.py FILE.bin                     (summary + the TSVs beside it)
    python3 object_order_read.py FILE.bin --print             (also print every record, pretty)
    python3 object_order_read.py FILE.bin --print --frames 7535-7560 --kind step,contact
    python3 object_order_read.py FILE.bin --no-tsv --print --limit 50

--print filters: --kind (arm, load, link, actor_add, actor_del, actor_phive, body_add, body_del, owner, body_meta,
mesh, scene, scene_comp, shape, shape_inst, scmgr, tile, step, contact, cand, test, str, end; default all but str),
--frames A-B (inclusive),
--limit N. --contact-min (default 1.0 units/s) is the speed change that makes a contact."""
import argparse
import csv
import math
import struct
import sys
from typing import Any

MAGIC = 0x44524F4F  # "OORD"
TPHY_MAGIC = 0x59485054  # "TPHY": trajectory physics logs (trajectory_physics_read.py)
V1_MAGIC = 0x474F4C4F  # "OLOG": the first test files (version 1)
REC_FMT = "<IBBHIIIIQQQ6f"
REC_SIZE = struct.calcsize(REC_FMT)
HDR2_FMT = "<IHHIIIII40s40s"  # v2: magic, version, rec_size, game_rev, main_base, start_frame, tick_hz, flags, str, map
HDR2_SIZE = struct.calcsize(HDR2_FMT)
HDR1_FMT = "<IHH" + "I" * 11 + "40s40s"  # v1
HDR1_SIZE = struct.calcsize(HDR1_FMT)

KINDS = {1: "ARM", 2: "LOAD", 3: "LINK", 4: "ACTOR_ADD", 5: "ACTOR_DEL", 6: "BODY_ADD", 7: "BODY_DEL", 8: "STEP",
         9: "STR", 10: "END", 11: "CAND", 12: "TEST", 13: "SCENE", 14: "SCENE_COMP", 15: "ACTOR_PHIVE",
         16: "SHAPE", 17: "SHAPE_INST", 18: "SCMGR", 19: "TILE", 20: "OWNER", 21: "BODY_META", 22: "MESH",
         23: "HIT", 24: "HIT_DETAIL", 25: "MESH_ORDER", 26: "TRACK"}
MESH_CLASS_NAMES = {0: "none", 1: "floor", 2: "wall", 3: "ceiling", 4: "mixed"}
TEST_KINDS = {1: "pair", 2: "swept", 3: "query"}
# Scene component slots (FINDINGS 9.3 / the game's component name table: slots 5..40; 0..4 empty in 1.1.1)
SCENE_COMPONENT_NAMES = [
    "", "", "", "", "",
    "PlayingInfoMgr", "GlobalGameParameterTable", "BancLoadMgr", "LocationMgr", "NavMeshMgr",
    "StaticCompoundBodyMgr", "PhiveVolumeStatsMgr", "AutoSaveMgr", "LoadProgressMgr", "ModelViewer",
    "ResidentActorMgr", "BakeLoadMgr", "OwnedHorseMgr", "MinigameMgr", "TimerMgr",
    "LoadingPauseMgr", "AmiiboMgr", "WarpMgr", "OptimizeChangeBancMgr", "SystemCullingMgr",
    "DropMgr", "LimiterActorCountMgr", "CompoundNavMeshObjectMgr", "GameSafetyMgr", "AreaCullingMgr",
    "RouteRailMgr", "DungeonMgr", "OcarinaMgr", "OcarinaCreationMgr", "NaviMgr",
    "AutoPlacementMgr", "NpcMgr", "AgonyStoneTargetMgr", "FoliageLoadMgr", "EventSubstituteStarterMgr",
    "EnvAnimalMgr",
]
SCMGR_LIST_NAMES = {0: "manager", 1: "pending", 2: "loading", 3: "active", 4: "retiring", 5: "active_slots"}


def scene_component_name(slot: int) -> str:
    return SCENE_COMPONENT_NAMES[slot] if 0 <= slot < len(SCENE_COMPONENT_NAMES) else ""


def fbits(u: int) -> float:
    return struct.unpack("<f", struct.pack("<I", u & 0xFFFFFFFF))[0]


def cstr(b: bytes) -> str:
    return b.split(b"\0", 1)[0].decode("utf-8", errors="replace")


def read_log(path: str) -> tuple[dict[str, Any], list[dict[str, Any]]]:
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 8:
        raise SystemExit(f"{path}: {len(data)} bytes: not an object order log")
    magic, version, rec_size = struct.unpack_from("<IHH", data, 0)
    if rec_size != REC_SIZE:
        raise SystemExit(f"{path}: record size {rec_size}, this reader knows {REC_SIZE}")
    hdr: dict[str, Any] = {"magic": magic, "version": version, "rec_size": rec_size}
    names: dict[int, str] = {}
    v1_strs: bytes | None = None
    if magic == V1_MAGIC and len(data) >= HDR1_SIZE:
        h = struct.unpack_from(HDR1_FMT, data, 0)
        hdr.update({"game_rev": h[3], "main_base": h[4], "start_frame": h[5], "frames": h[6], "records": h[7],
                    "kept": h[8], "tick_hz": h[9], "cost_max_us": h[10], "cost_avg_us": h[11], "ticks": h[12],
                    "strs_size": h[13], "version_str": cstr(h[14]), "map": cstr(h[15])})
        v1_strs = data[HDR1_SIZE:HDR1_SIZE + int(h[13])]
        recs_at = HDR1_SIZE + int(h[13])
        count = int(h[8])
    elif magic in (MAGIC, TPHY_MAGIC) and len(data) >= HDR2_SIZE:
        h = struct.unpack_from(HDR2_FMT, data, 0)
        hdr.update({"game_rev": h[3], "main_base": h[4], "start_frame": h[5], "tick_hz": h[6], "flags": h[7],
                    "version_str": cstr(h[8]), "map": cstr(h[9])})
        recs_at = HDR2_SIZE
        count = (len(data) - HDR2_SIZE) // REC_SIZE
    else:
        raise SystemExit(f"{path}: magic {magic:#x} version {version} isn't an object order log this reader knows")
    if recs_at + count * REC_SIZE > len(data):
        raise SystemExit(f"{path}: {len(data)} bytes: too short for {count} records")

    def v1_name(name_id: int) -> str:
        if v1_strs is None or not name_id or name_id >= len(v1_strs):
            return ""
        return cstr(v1_strs[name_id:])

    str_records = magic == TPHY_MAGIC or version >= 2  # (TPHY v1 has STR records, not a v1 string table)
    recs: list[dict[str, Any]] = []
    for i in range(count):
        raw = data[recs_at + i * REC_SIZE:recs_at + (i + 1) * REC_SIZE]
        (frame, kind, sub, name_id, a, b, c, d, addr, ident, x0, f0, f1, f2, f3, f4, f5) = struct.unpack(REC_FMT, raw)
        if not str_records:
            nm = v1_name(name_id)
            pack = v1_name(d & 0xFFFF) if kind == 4 else ""
        else:
            # LINK/STEP/CAND/TEST/HIT/HIT_DETAIL use name_id as the trajectory track index, not a string id
            nm = "" if kind in (3, 8, 9, 11, 12, 23, 24) else names.get(name_id, "")
            pack = names.get(d & 0xFFFF, "") if kind == 4 else ""
        rec: dict[str, Any] = {"frame": frame, "kind": kind, "kind_name": KINDS.get(kind, f"?{kind}"), "sub": sub,
                               "name_id": name_id, "name": nm, "pack": pack, "a": a, "b": b, "c": c, "d": d,
                               "addr": addr, "id": ident, "x0": x0, "f": (f0, f1, f2, f3, f4, f5)}
        if str_records and kind == 9:  # a name: a = id, the text from byte 12
            text = cstr(raw[12:])
            names[int(a)] = text
            rec["text"] = text
        if kind == 11:  # a candidate list chunk: ids from byte 24 (up to 12 u32)
            rec["ids"] = list(struct.unpack_from("<%dI" % min(int(c), 12), raw, 24))
        recs.append(rec)
    return hdr, recs


def write_tsv(path: str, columns: list[str], rows: list[dict[str, Any]]) -> None:
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=columns, delimiter="\t", extrasaction="ignore")
        w.writeheader()
        for row in rows:
            w.writerow({k: row.get(k, "") for k in columns})


def build_tables(recs: list[dict[str, Any]], contact_min: float,
                 main_base: int = 0, version: int = 0) -> dict[str, list[dict[str, Any]]]:
    actor_rows: list[dict[str, Any]] = []
    link_rows: list[dict[str, Any]] = []
    step_rows: list[dict[str, Any]] = []
    body_rows: list[dict[str, Any]] = []
    owner_rows: list[dict[str, Any]] = []
    body_meta_rows: list[dict[str, Any]] = []
    mesh_rows: list[dict[str, Any]] = []
    mesh_order_rows: list[dict[str, Any]] = []
    cand_rows: list[dict[str, Any]] = []
    test_rows: list[dict[str, Any]] = []
    hit_rows: list[dict[str, Any]] = []
    hit_detail_rows: list[dict[str, Any]] = []
    scene_rows: list[dict[str, Any]] = []
    scene_component_rows: list[dict[str, Any]] = []
    shape_rows: list[dict[str, Any]] = []
    shape_instance_rows: list[dict[str, Any]] = []
    scmgr_rows: list[dict[str, Any]] = []
    tile_rows: list[dict[str, Any]] = []
    track_rows: list[dict[str, Any]] = []
    actor_by_addr: dict[int, dict[str, Any]] = {}
    owner_by_addr: dict[int, dict[str, Any]] = {}
    shape_children: dict[int, list[int]] = {}
    mesh_areas: dict[int, tuple[float, float, float, float]] = {}
    tests_run = 0
    instances_run = 0
    creation = 0

    def hex_or_blank(value: Any) -> str:
        return f"{int(value):#x}" if value else ""

    for r in recs:
        k = r["kind"]
        if k == 3:  # LINK
            f = r["f"]
            link_rows.append({"frame": r["frame"], "track": int(r.get("name_id", 0)),
                              "x": f[0], "y": f[1], "z": f[2], "vx": f[3], "vy": f[4],
                              "vz": f[5], "facing": fbits(int(r["a"])), "substeps": r["d"]})
        elif k in (4, 5):  # ACTOR_ADD / DEL
            if k == 4:
                creation += 1
                f = r["f"]
                row = {"op": "add", "creation": creation, "frame": r["frame"], "walk_pos": r["a"],
                       "name": r["name"], "pack": r["pack"], "state": r["b"],
                       "instance_id": f"{int(r['id']):#x}",
                       "layout_file": f"{int(r['x0']):#x}" if r["x0"] else "",
                       "layout_off": f"{int(r['c']):#x}" if r["c"] else "",
                       "layout_type": f"{(int(r['d']) >> 16) & 0xFFFF:#x}" if r["c"] else "",
                       "phive_layout_file": "", "phive_layout_off": "", "phive_layout_type": "",
                       "actor_addr": f"{int(r['addr']):#x}", "x": f[0], "y": f[1], "z": f[2]}
                actor_rows.append(row)
                actor_by_addr[int(r["addr"])] = row
            else:
                actor_rows.append({"op": "del", "frame": r["frame"], "walk_pos": r["a"],
                                   "actor_addr": f"{int(r['addr']):#x}"})
        elif k == 15:  # ACTOR_PHIVE: the same actor's Phive layout entry (PreActor+0xC0)
            phive_row: dict[str, Any] | None = actor_by_addr.get(int(r["addr"]))
            if phive_row is not None:
                phive_row["phive_layout_file"] = hex_or_blank(r["x0"])
                phive_row["phive_layout_off"] = f"{int(r['a']):#x}" if r["a"] else ""
                phive_row["phive_layout_type"] = f"{int(r['b']):#x}" if r["b"] else ""
        elif k == 13:  # SCENE: a snapshot of the current scene and its component table
            scene_rows.append({"frame": r["frame"], "scene": hex_or_blank(r["addr"]),
                               "scene_mgr": hex_or_blank(r["id"]), "components": hex_or_blank(r["x0"]),
                               "count": r["a"], "new_scene": r["b"]})
        elif k == 14:  # SCENE_COMP: one row of the scene component table
            slot = int(r["a"])
            vt = int(r["x0"])
            scene_component_rows.append({
                "frame": r["frame"], "scene": hex_or_blank(r["id"]), "slot": slot,
                "name": scene_component_name(slot), "component": hex_or_blank(r["addr"]),
                "vtable": hex_or_blank(vt),
                "vtable_offset": f"{vt - main_base:#x}" if vt and main_base else ""})
        elif k == 16:  # SHAPE: a body shape and, for a compound, its instance count
            vt = int(r["x0"])
            shape_rows.append({"frame": r["frame"], "shape": hex_or_blank(r["addr"]),
                               "vtable": hex_or_blank(vt),
                               "vtable_offset": f"{vt - main_base:#x}" if vt and main_base else "",
                               "type": r["a"], "compound": int(r["c"]), "instances": r["b"], "size": r["d"]})
        elif k == 17:  # SHAPE_INST: one child instance of a compound shape, in array order
            f = r["f"]
            shape_instance_rows.append({
                "order": instances_run, "frame": r["frame"], "parent_shape": hex_or_blank(r["addr"]),
                "index": r["a"], "child_shape": hex_or_blank(r["id"]), "child_vtable": hex_or_blank(r["x0"]),
                "child_type": r["d"], "leaf": f"{int(r['b']):#x}", "shape_tag": r["c"],
                "x": f[0], "y": f[1], "z": f[2]})
            shape_children.setdefault(int(r["addr"]), []).append(int(r["id"]))
            instances_run += 1
        elif k == 22:  # MESH: an hknpMeshShape's local-surface geometry summary
            f = r["f"]
            cls = int(r["b"])
            mesh_rows.append({"frame": r["frame"], "shape": hex_or_blank(r["addr"]),
                              "triangles": r["a"], "class": cls,
                              "class_name": MESH_CLASS_NAMES.get(cls, f"?{cls}"),
                              "sections": r["c"], "total_area": f[0], "floor_area": f[1],
                              "wall_area": f[2], "ceiling_area": f[3],
                              "floor_fraction": f[4], "wall_fraction": f[5]})
            mesh_areas[int(r["addr"])] = (float(f[0]), float(f[1]), float(f[2]), float(f[3]))
        elif k == 25:  # MESH_ORDER: stored vertex/primitive order and decoded triangle order hashes
            mesh_order_rows.append({"frame": r["frame"], "shape": hex_or_blank(r["addr"]),
                                    "triangles": r["a"], "sections": r["b"],
                                    "primitives": r["c"], "vertices": r["d"],
                                    "storage_hash": f"{int(r['id']):#x}" if r["id"] else "",
                                    "geometry_hash": f"{int(r['x0']):#x}" if r["x0"] else ""})
        elif k == 18:  # SCMGR: manager summary (list 0) or a tile list snapshot (1..4)
            f = r["f"]
            lid = int(r["a"])
            row: dict[str, Any] = {"frame": r["frame"], "manager": hex_or_blank(r["addr"]), "list": lid,
                                   "list_name": SCMGR_LIST_NAMES.get(lid, f"?{lid}"), "count": "",
                                   "builtin_loaded": "", "builtin_state": "", "grid_x": "", "grid_z": "",
                                   "active": "", "center_x": "", "center_z": ""}
            if lid == 0:
                row.update({"builtin_loaded": hex_or_blank(r["id"]), "builtin_state": r["b"],
                            "grid_x": int(r["c"]) & 0xFFFF, "grid_z": (int(r["c"]) >> 16) & 0xFFFF,
                            "active": r["d"], "center_x": f[0], "center_z": f[1]})
            else:
                row["count"] = r["b"]
            scmgr_rows.append(row)
        elif k == 19:  # TILE: a StaticCompoundBodyMgr tile entry in one of its lists
            lid = int(r["a"])
            packed = int(r["d"])
            if packed == 0xFFFFFFFF:
                tile_x, tile_z = "", ""
            else:
                tile_x = packed & 0xFFFF
                tile_z = (packed >> 16) & 0xFFFF
                if tile_x >= 0x8000:
                    tile_x -= 0x10000
                if tile_z >= 0x8000:
                    tile_z -= 0x10000
            tile_rows.append({"frame": r["frame"], "list": lid,
                              "list_name": SCMGR_LIST_NAMES.get(lid, f"?{lid}"), "order": r["b"],
                              "entry": hex_or_blank(r["addr"]), "name": r["name"], "state": r["c"],
                              "tile_x": tile_x, "tile_z": tile_z, "loaded": hex_or_blank(r["id"]),
                              "handle": hex_or_blank(r["x0"])})
        elif k == 20:  # OWNER: phive's owner object (class, actor, flags)
            vt = int(r["x0"])
            flags = (int(r["b"]) << 32) | int(r["a"])
            iid = (int(r["d"]) << 32) | int(r["c"])
            orow = {"frame": r["frame"], "owner": hex_or_blank(r["addr"]),
                    "owner_vtable": hex_or_blank(vt),
                    "owner_vtable_offset": f"{vt - main_base:#x}" if vt and main_base else "",
                    "actor": hex_or_blank(r["id"]), "actor_name": r["name"],
                    "actor_instance_id": f"{iid:#x}" if iid else "",
                    "actor_state": int(r["sub"]), "owner_flags": f"{flags:#x}"}
            owner_rows.append(orow)
            owner_by_addr[int(r["addr"])] = orow
        elif k == 21:  # BODY_META: flags/id/filter and the six bound floats at body+0x60
            f = r["f"]
            flags = (int(r["b"]) << 32) | int(r["a"])
            body_meta_rows.append({"frame": r["frame"], "body": hex_or_blank(r["addr"]),
                                   "flags": f"{flags:#x}", "body_id": hex_or_blank(r["c"]),
                                   "filter": hex_or_blank(r["d"]),
                                   "aabb_a_x": f[0], "aabb_a_y": f[1], "aabb_a_z": f[2],
                                   "aabb_b_x": f[3], "aabb_b_y": f[4], "aabb_b_z": f[5]})
        elif k in (6, 7):  # BODY_ADD / DEL
            if k == 6:
                f = r["f"]
                b = int(r["b"])
                ow = owner_by_addr.get(int(r["id"]), {})
                body_rows.append({"op": "add", "frame": r["frame"], "world": b & 0xFF, "index": r["a"],
                                  "layer": (b >> 8) & 0xFF, "number": (b >> 16) & 0xFF, "in_world": (b >> 24) & 0xFF,
                                  "body_addr": f"{int(r['addr']):#x}", "owner": f"{int(r['id']):#x}",
                                  "owner_actor": ow.get("actor", ""),
                                  "owner_actor_name": ow.get("actor_name", ""),
                                  "owner_vtable_offset": ow.get("owner_vtable_offset", ""),
                                  "owner_flags": ow.get("owner_flags", ""),
                                  "shape": f"{int(r['x0']):#x}", "hit_mask": f"{int(r['c']):#x}",
                                  "motion_id": r["d"], "x": f[0], "y": f[1], "z": f[2]})
            else:
                body_rows.append({"op": "del", "frame": r["frame"],
                                  "world": r["b"] if version >= 5 else "",
                                  "index": r["a"] if version >= 5 else "",
                                  "body_addr": f"{int(r['addr']):#x}"})
        elif k == 11:  # CAND: a broadphase candidate list chunk
            for i, raw in enumerate(r.get("ids", [])):
                cand_rows.append({"frame": r["frame"], "track": int(r.get("name_id", 0)),
                                  "sub": r["sub"], "list_count": r["a"],
                                  "index": int(r["b"]) + i, "raw": f"{int(raw):#010x}",
                                  "body_index": int(raw) & 0xFFFFFF, "flags": (int(raw) >> 24) & 0xFF})
        elif k == 12:  # TEST: a collision test run
            tests_run += 1
            test_rows.append({"order": tests_run, "test_seq": r["c"], "frame": r["frame"],
                              "track": int(r.get("name_id", 0)), "sub": r["sub"],
                              "test": TEST_KINDS.get(int(r["a"]), f"?{r['a']}"), "flag": r["b"],
                              "arg1": f"{int(r['addr']):#x}" if r["addr"] else "",
                              "arg2": f"{int(r['id']):#x}" if r["id"] else "",
                              "arg3": f"{int(r['x0']):#x}" if r["x0"] else ""})
        elif k == 23:  # HIT: a contact result (trajectory physics v2)
            f = r["f"]
            d = int(r["d"])
            hit_rows.append({"frame": r["frame"], "track": int(r.get("name_id", 0)),
                             "sub": r["sub"], "test_seq": r["a"],
                             "shape_key_a": hex_or_blank(r["b"]), "shape_key_b": hex_or_blank(r["c"]),
                             "event_type": d & 0xFFFF, "event_flags": (d >> 16) & 0xFFFF,
                             "body_a": hex_or_blank(r["addr"]), "body_b": hex_or_blank(r["id"]),
                             "node": hex_or_blank(r["x0"]),
                             "x": f[0], "y": f[1], "z": f[2], "nx": f[3], "ny": f[4], "nz": f[5]})
        elif k == 24:  # HIT_DETAIL: body ids/shape pointers/depth/second point
            f = r["f"]
            hit_detail_rows.append({"frame": r["frame"], "track": int(r.get("name_id", 0)),
                                    "sub": r["sub"], "test_seq": r["a"],
                                    "event_body_id0": hex_or_blank(r["b"]),
                                    "event_body_id1": hex_or_blank(r["c"]),
                                    "add_kind": r["d"], "shape_a": hex_or_blank(r["addr"]),
                                    "shape_b": hex_or_blank(r["id"]), "event": hex_or_blank(r["x0"]),
                                    "depth": f[0], "x_b": f[1], "y_b": f[2], "z_b": f[3]})
        elif k == 8:  # STEP
            f = r["f"]
            step_rows.append({"frame": r["frame"], "track": int(r.get("name_id", 0)),
                              "sub": r["sub"], "first": int(r["d"]) & 1,
                              "vx": fbits(int(r["a"])), "vy": fbits(int(r["b"])), "vz": fbits(int(r["c"])),
                              "from_x": f[0], "from_y": f[1], "from_z": f[2],
                              "to_x": f[3], "to_y": f[4], "to_z": f[5]})
        elif k == 26:  # TRACK: a tracked character's identity (Link 0, held Cucco 1)
            active = bool(r["id"])
            track_rows.append({"frame": r["frame"], "track": r["a"], "active": int(active),
                               "actor": hex_or_blank(r["addr"]), "actor_name": r["name"],
                               "motion": hex_or_blank(r["id"]), "body": hex_or_blank(r["x0"])})
    def surface_totals(shape: int, path: set[int]) -> tuple[float, float, float, float]:
        if shape in mesh_areas:
            return mesh_areas[shape]
        if shape in path:
            return (0.0, 0.0, 0.0, 0.0)
        path.add(shape)
        total = floor = wall = ceiling = 0.0
        for child in shape_children.get(shape, []):
            t, f, w, c = surface_totals(child, path)
            total += t
            floor += f
            wall += w
            ceiling += c
        path.remove(shape)
        return (total, floor, wall, ceiling)

    for row in body_rows:
        if row.get("op") != "add" or not row.get("shape"):
            continue
        total, floor, wall, ceiling = surface_totals(int(row["shape"], 16), set())
        if total <= 0.0:
            continue
        ff, wf, cf = floor / total, wall / total, ceiling / total
        if ff >= 0.6:
            cls = "floor"
        elif wf >= 0.6:
            cls = "wall"
        elif cf >= 0.6:
            cls = "ceiling"
        else:
            cls = "mixed"
        row.update({"surface_class": cls, "surface_total_area": total, "surface_floor_area": floor,
                    "surface_wall_area": wall, "surface_ceiling_area": ceiling})

    contact_rows: list[dict[str, Any]] = []
    for i in range(len(step_rows) - 1):
        s, nxt = step_rows[i], step_rows[i + 1]
        if s["frame"] != nxt["frame"]:
            continue
        dvx = float(nxt["vx"]) - float(s["vx"])
        dvy = float(nxt["vy"]) - float(s["vy"])
        dvz = float(nxt["vz"]) - float(s["vz"])
        length = math.sqrt(dvx * dvx + dvy * dvy + dvz * dvz)
        if length < contact_min:
            continue
        nx, ny, nz = dvx / length, dvy / length, dvz / length
        speed_in = float(s["vx"]) * nx + float(s["vy"]) * ny + float(s["vz"]) * nz
        speed_out = float(nxt["vx"]) * nx + float(nxt["vy"]) * ny + float(nxt["vz"]) * nz
        contact_rows.append({"frame": s["frame"], "track": s.get("track", 0), "sub": s["sub"],
                             "x": s["to_x"], "y": s["to_y"], "z": s["to_z"],
                             "nx": nx, "ny": ny, "nz": nz, "in": speed_in, "out": speed_out,
                             "ratio": (speed_out / speed_in) if speed_in else ""})
    return {"actors": actor_rows, "links": link_rows, "steps": step_rows, "contacts": contact_rows,
            "bodies": body_rows, "owners": owner_rows, "body_meta": body_meta_rows, "meshes": mesh_rows,
            "mesh_orders": mesh_order_rows,
            "candidates": cand_rows, "tests": test_rows, "hits": hit_rows, "hit_details": hit_detail_rows,
            "scenes": scene_rows,
            "scene_components": scene_component_rows, "shapes": shape_rows,
            "shape_instances": shape_instance_rows, "scmgr": scmgr_rows, "tiles": tile_rows,
            "tracks": track_rows}


def pretty(r: dict[str, Any]) -> str:
    """one record as a line"""
    f = r["f"]
    k = r["kind"]
    fr = f"f{r['frame']:<6}"
    if k == 1:
        return f"{fr} ARM        {'recording started' if r['a'] else 'stopped'}"
    if k == 2:
        return f"{fr} LOAD       map \"{r['name']}\""
    if k == 3:
        return (f"{fr} LINK       track {r.get('name_id', 0)} pos ({f[0]:.3f}, {f[1]:.3f}, {f[2]:.3f}) "
                f"v ({f[3]:.3f}, {f[4]:.3f}, {f[5]:.3f}) facing {fbits(int(r['a'])):.1f} substeps {r['d']}")
    if k == 4:
        layout = f" layout off {int(r['c']):#x}" if r["c"] else ""
        inst = f" inst {int(r['id']):#x}" if r["id"] else ""
        return (f"{fr} ACTOR_ADD  #{int(r['a']) + 1} walk {r['a']:<4} \"{r['name']}\" pack \"{r['pack']}\" "
                f"state {r['b']}{inst}{layout} addr {int(r['addr']):#x} pos ({f[0]:.2f}, {f[1]:.2f}, {f[2]:.2f})")
    if k == 5:
        return f"{fr} ACTOR_DEL  walk {r['a']} addr {int(r['addr']):#x}"
    if k == 6:
        b = int(r["b"])
        return (f"{fr} BODY_ADD   w{b & 0xFF} idx {r['a']:<5} layer {(b >> 8) & 0xFF} num {(b >> 16) & 0xFF} "
                f"in_world {(b >> 24) & 0xFF} mask {int(r['c']):#x} motion {r['d']} owner {int(r['id']):#x} "
                f"shape {int(r['x0']):#x} addr {int(r['addr']):#x} pos ({f[0]:.2f}, {f[1]:.2f}, {f[2]:.2f})")
    if k == 7:
        return f"{fr} BODY_DEL   w{r['b']} idx {r['a']} addr {int(r['addr']):#x}"
    if k == 8:
        return (f"{fr} STEP       sub {r['sub']} ({f[0]:.3f}, {f[1]:.3f}, {f[2]:.3f}) -> ({f[3]:.3f}, {f[4]:.3f}, "
                f"{f[5]:.3f}) v ({fbits(int(r['a'])):.3f}, {fbits(int(r['b'])):.3f}, {fbits(int(r['c'])):.3f})")
    if k == 9:
        return f"{fr} STR        {r['a']} \"{r['text']}\""
    if k == 10:
        return (f"{fr} END        {r['a']} records, {r['b']} frames, cost avg {r['c']} us max {r['d']} us "
                f"over {r['addr']} frames")
    if k == 11:
        ids = ", ".join(f"{int(v) & 0xFFFFFF}:{int(v) >> 24}" for v in r.get("ids", []))
        return (f"{fr} CAND       sub {r['sub']} [{r['b']}..{int(r['b']) + int(r['c']) - 1} of {r['a']}] "
                f"body_index:flags {ids}")
    if k == 12:
        which = TEST_KINDS.get(int(r["a"]), f"?{r['a']}")
        if which == "pair":
            return (f"{fr} TEST       sub {r['sub']} pair       body/entry {int(r['addr']):#x} "
                    f"body {int(r['id']):#x}")
        if which == "swept":
            return (f"{fr} TEST       sub {r['sub']} swept      entry {int(r['addr']):#x} bodyA {int(r['id']):#x} "
                    f"bodyB {int(r['x0']):#x} flag {r['b']}")
        return (f"{fr} TEST       sub {r['sub']} query      entry {int(r['addr']):#x} body {int(r['id']):#x} "
                f"flag {r['b']}")
    if k == 13:
        return (f"{fr} SCENE      scene {int(r['addr']):#x} mgr {int(r['id']):#x} components "
                f"{int(r['x0']):#x} count {r['a']}{' (new)' if r['b'] else ''}")
    if k == 14:
        slot = int(r["a"])
        return (f"{fr} SCENE_COMP slot {slot:<2} {scene_component_name(slot) or '?':<24} "
                f"{int(r['addr']):#x} vt {int(r['x0']):#x}")
    if k == 15:
        return (f"{fr} ACTOR_PHIVE addr {int(r['addr']):#x} file {int(r['x0']):#x} off {r['a']:#x} "
                f"type {r['b']:#x}")
    if k == 16:
        return (f"{fr} SHAPE      addr {int(r['addr']):#x} type {r['a']} vt {int(r['x0']):#x} "
                f"{'compound ' + str(r['b']) + ' instances' if r['c'] else 'not a compound'}")
    if k == 17:
        return (f"{fr} SHAPE_INST parent {int(r['addr']):#x} [{r['a']}] child {int(r['id']):#x} "
                f"type {r['d']} tag {r['c']} leaf {r['b']:#x} t ({f[0]:.2f}, {f[1]:.2f}, {f[2]:.2f})")
    if k == 18:
        lid = int(r["a"])
        if lid == 0:
            return (f"{fr} SCMGR      manager {int(r['addr']):#x} builtin state {r['b']} loaded {int(r['id']):#x} "
                    f"grid {int(r['c']) & 0xFFFF}x{(int(r['c']) >> 16) & 0xFFFF} active {r['d']} "
                    f"center ({f[0]:.2f}, {f[1]:.2f})")
        return (f"{fr} SCMGR      manager {int(r['addr']):#x} list {lid} {SCMGR_LIST_NAMES.get(lid, '?')} "
                f"count {r['b']}")
    if k == 19:
        lid = int(r["a"])
        coords = "" if int(r["d"]) == 0xFFFFFFFF else f" coords ({int(r['d']) & 0xFFFF}, {(int(r['d']) >> 16) & 0xFFFF})"
        return (f"{fr} TILE       list {lid} {SCMGR_LIST_NAMES.get(lid, '?')} #{r['b']} \"{r['name']}\" "
                f"entry {int(r['addr']):#x} state {r['c']} loaded {int(r['id']):#x}{coords}")
    if k == 20:
        flags = (int(r["b"]) << 32) | int(r["a"])
        iid = (int(r["d"]) << 32) | int(r["c"])
        return (f"{fr} OWNER      owner {int(r['addr']):#x} vt {int(r['x0']):#x} actor {int(r['id']):#x} "
                f"\"{r['name']}\" iid {iid:#x} state {r['sub']} flags {flags:#x}")
    if k == 21:
        flags = (int(r["b"]) << 32) | int(r["a"])
        return (f"{fr} BODY_META  addr {int(r['addr']):#x} flags {flags:#x} id {int(r['c']):#x} "
                f"filter {int(r['d']):#x} box ({f[0]:.2f},{f[1]:.2f},{f[2]:.2f}) "
                f"({f[3]:.2f},{f[4]:.2f},{f[5]:.2f})")
    if k == 22:
        cls = int(r["b"])
        return (f"{fr} MESH       shape {int(r['addr']):#x} tris {r['a']} class "
                f"{MESH_CLASS_NAMES.get(cls, f'?{cls}')} sections {r['c']} area {f[0]:.2f} "
                f"(floor {f[1]:.2f}, wall {f[2]:.2f}, ceiling {f[3]:.2f})")
    if k == 25:
        return (f"{fr} MESH_ORDER shape {int(r['addr']):#x} tris {r['a']} sections {r['b']} "
                f"prims {r['c']} verts {r['d']} storage {int(r['id']):#x} geometry {int(r['x0']):#x}")
    if k == 26:
        return (f"{fr} TRACK      {r['a']} {'"' + r['name'] + '"' if r['name'] else '(inactive)'} "
                f"actor {int(r['addr']):#x} motion {int(r['id']):#x} body {int(r['x0']):#x}")
    if k == 23:
        d = int(r["d"])
        return (f"{fr} HIT        sub {r['sub']} seq {r['a']} keys {int(r['b']):#x}/{int(r['c']):#x} "
                f"bodyA {int(r['addr']):#x} bodyB {int(r['id']):#x} type {d & 0xFFFF} "
                f"flags {d >> 16:#x} point ({f[0]:.3f},{f[1]:.3f},{f[2]:.3f}) "
                f"normal ({f[3]:.3f},{f[4]:.3f},{f[5]:.3f})")
    if k == 24:
        return (f"{fr} HIT_DETAIL sub {r['sub']} seq {r['a']} kind {r['d']} shapeA {int(r['addr']):#x} "
                f"shapeB {int(r['id']):#x} ids {int(r['b']):#x}/{int(r['c']):#x} depth {f[0]:.3f} "
                f"pointB ({f[1]:.3f},{f[2]:.3f},{f[3]:.3f})")
    return f"{fr} ?{k}"


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("bin", help="the object order log (.bin)")
    ap.add_argument("--contact-min", type=float, default=1.0,
                    help="speed change (units/s) between two substeps to call it a contact (default 1.0)")
    ap.add_argument("--no-tsv", action="store_true", help="don't write the TSVs")
    ap.add_argument("--print", action="store_true", help="print the records, one line each")
    ap.add_argument("--kind", default="", help="with --print: comma-separated kinds (default all but str)")
    ap.add_argument("--frames", default="", help="with --print: A-B, inclusive frame range")
    ap.add_argument("--limit", type=int, default=0, help="with --print: print at most this many records")
    args = ap.parse_args()

    hdr, recs = read_log(args.bin)
    base = args.bin[:-4] if args.bin.lower().endswith(".bin") else args.bin
    tables = build_tables(recs, args.contact_min, int(hdr.get("main_base", 0)), int(hdr.get("version", 0)))

    if not args.no_tsv:
        write_tsv(base + "_actors.tsv",
                  ["op", "creation", "frame", "walk_pos", "name", "pack", "state", "instance_id", "layout_file",
                   "layout_off", "layout_type", "phive_layout_file", "phive_layout_off", "phive_layout_type",
                   "actor_addr", "x", "y", "z"], tables["actors"])
        write_tsv(base + "_tracks.tsv",
                  ["frame", "track", "active", "actor", "actor_name", "motion", "body"], tables["tracks"])
        write_tsv(base + "_links.tsv",
                  ["frame", "track", "x", "y", "z", "vx", "vy", "vz", "facing", "substeps"], tables["links"])
        write_tsv(base + "_steps.tsv",
                  ["frame", "track", "sub", "first", "vx", "vy", "vz", "from_x", "from_y", "from_z", "to_x", "to_y",
                   "to_z"], tables["steps"])
        write_tsv(base + "_contacts.tsv",
                  ["frame", "sub", "x", "y", "z", "nx", "ny", "nz", "in", "out", "ratio"], tables["contacts"])
        write_tsv(base + "_bodies.tsv",
                  ["op", "frame", "world", "index", "layer", "number", "in_world", "body_addr", "owner",
                   "owner_actor", "owner_actor_name", "owner_vtable_offset", "owner_flags", "shape",
                   "surface_class", "surface_total_area", "surface_floor_area", "surface_wall_area",
                   "surface_ceiling_area", "hit_mask", "motion_id", "x", "y", "z"], tables["bodies"])
        write_tsv(base + "_owners.tsv",
                  ["frame", "owner", "owner_vtable", "owner_vtable_offset", "actor", "actor_name",
                   "actor_instance_id", "actor_state", "owner_flags"], tables["owners"])
        write_tsv(base + "_body_meta.tsv",
                  ["frame", "body", "flags", "body_id", "filter", "aabb_a_x", "aabb_a_y", "aabb_a_z",
                   "aabb_b_x", "aabb_b_y", "aabb_b_z"], tables["body_meta"])
        write_tsv(base + "_meshes.tsv",
                  ["frame", "shape", "triangles", "class", "class_name", "sections", "total_area", "floor_area",
                   "wall_area", "ceiling_area", "floor_fraction", "wall_fraction"], tables["meshes"])
        write_tsv(base + "_mesh_orders.tsv",
                  ["frame", "shape", "triangles", "sections", "primitives", "vertices", "storage_hash",
                   "geometry_hash"], tables["mesh_orders"])
        write_tsv(base + "_candidates.tsv",
                  ["frame", "track", "sub", "list_count", "index", "raw", "body_index", "flags"],
                  tables["candidates"])
        write_tsv(base + "_tests.tsv",
                  ["order", "test_seq", "frame", "track", "sub", "test", "flag", "arg1", "arg2", "arg3"],
                  tables["tests"])
        write_tsv(base + "_scenes.tsv",
                  ["frame", "scene", "scene_mgr", "components", "count", "new_scene"], tables["scenes"])
        write_tsv(base + "_scene_components.tsv",
                  ["frame", "scene", "slot", "name", "component", "vtable", "vtable_offset"],
                  tables["scene_components"])
        write_tsv(base + "_shapes.tsv",
                  ["frame", "shape", "vtable", "vtable_offset", "type", "compound", "instances", "size"],
                  tables["shapes"])
        write_tsv(base + "_shape_instances.tsv",
                  ["order", "frame", "parent_shape", "index", "child_shape", "child_vtable", "child_type", "leaf",
                   "shape_tag", "x", "y", "z"], tables["shape_instances"])
        write_tsv(base + "_scmgr.tsv",
                  ["frame", "manager", "list", "list_name", "count", "builtin_loaded", "builtin_state", "grid_x",
                   "grid_z", "active", "center_x", "center_z"], tables["scmgr"])
        write_tsv(base + "_tiles.tsv",
                  ["frame", "list", "list_name", "order", "entry", "name", "state", "tile_x", "tile_z", "loaded",
                   "handle"], tables["tiles"])

    ends = [r for r in recs if r["kind"] == 10]
    end = ends[-1] if ends else None
    total = int(end["a"]) if end else len(recs)
    frames = int(end["b"]) if end else (int(recs[-1]["frame"]) - int(recs[0]["frame"]) if recs else 0)
    cost_avg = f"{end['c']}" if end else "?"
    cost_max = f"{end['d']}" if end else "?"
    loads = [r["name"] for r in recs if r["kind"] == 2]
    adds = sum(1 for r in tables["actors"] if r["op"] == "add")
    dels = sum(1 for r in tables["actors"] if r["op"] == "del")
    badds = sum(1 for r in tables["bodies"] if r["op"] == "add")
    bdels = sum(1 for r in tables["bodies"] if r["op"] == "del")
    print(f"object order log: v{hdr['version']} map {hdr['map']} game rev {hdr['game_rev']} "
          f"main {int(hdr['main_base']):#x} mod {hdr['version_str']} records {total}")
    print(f"  start frame {hdr['start_frame']}, spans {frames} frames; recorder cost avg {cost_avg} us, "
          f"max {cost_max} us")
    print(f"  map loads: {', '.join(loads) if loads else 'none'}")
    print(f"  actors: {adds} added, {dels} gone; bodies: {badds} added, {bdels} gone")
    if tables['owners'] or tables['body_meta']:
        print(f"  owners: {len(tables['owners'])} rows, body metadata: {len(tables['body_meta'])} rows")
    if tables['meshes']:
        classes = ", ".join(f"{n}={sum(1 for row in tables['meshes'] if row['class_name'] == n)}"
                            for n in ("floor", "wall", "ceiling", "mixed", "none")
                            if any(row["class_name"] == n for row in tables["meshes"]))
        print(f"  mesh shapes: {len(tables['meshes'])} rows ({classes}), "
              f"mesh order fingerprints: {len(tables['mesh_orders'])}")
    if tables['scenes'] or tables['scene_components']:
        print(f"  scene snapshots: {len(tables['scenes'])}, component rows: {len(tables['scene_components'])}")
    if tables['shapes'] or tables['shape_instances']:
        compounds = sum(1 for row in tables['shapes'] if row['compound'])
        print(f"  shapes: {len(tables['shapes'])} ({compounds} compounds), "
              f"compound instances: {len(tables['shape_instances'])}")
    if tables['scmgr'] or tables['tiles']:
        print(f"  StaticCompoundBodyMgr: {len(tables['scmgr'])} markers, {len(tables['tiles'])} tile rows")
    if tables['links'] or tables['steps'] or tables['tests']:
        print(f"  Link: {len(tables['links'])} frames, {len(tables['steps'])} substeps, "
              f"{len(tables['contacts'])} contacts (>= {args.contact_min:g} units/s)")
        clists = len({(int(r['frame']), int(r['sub'])) for r in tables['candidates']})
        print(f"  collision: {clists} candidate lists ({len(tables['candidates'])} ids), {len(tables['tests'])} tests run")
    if not args.no_tsv:
        print(f"  wrote {base}_{{actors,links,steps,contacts,bodies,owners,body_meta,meshes,mesh_orders,"
              f"candidates,tests,scenes,scene_components,shapes,shape_instances,scmgr,tiles}}.tsv")

    if args.print:
        wanted = {k.strip().lower() for k in args.kind.split(",") if k.strip()}
        lo = hi = None
        if args.frames:
            a, _, b = args.frames.partition("-")
            lo = int(a)
            hi = int(b) if b else lo
        contacts_at: dict[tuple[int, int], list[dict[str, Any]]] = {}
        for c in tables["contacts"]:
            contacts_at.setdefault((int(c["frame"]), int(c["sub"])), []).append(c)
        show_contact = not wanted or "contact" in wanted
        shown = 0
        print("-- records --")
        for r in recs:
            kind = str(r["kind_name"]).lower()
            if wanted:
                if kind not in wanted and not (kind == "step" and "contact" in wanted):
                    continue
            elif kind == "str":
                continue
            frame_no = int(r["frame"])
            if lo is not None and frame_no < lo:
                continue
            if hi is not None and frame_no > hi:
                continue
            if args.limit and shown >= args.limit:
                print(f"  ... (limit {args.limit})")
                break
            print("  " + pretty(r))
            shown += 1
            if show_contact and r["kind"] == 8:
                for c in contacts_at.get((int(r["frame"]), int(r["sub"])), []):
                    if args.limit and shown >= args.limit:
                        break
                    ratio = c["ratio"]
                    ratio_text = f"{ratio:.2f}" if isinstance(ratio, float) else "-"
                    print(f"       CONTACT  n ({c['nx']:.2f}, {c['ny']:.2f}, {c['nz']:.2f}) "
                          f"in {c['in']:.1f} out {c['out']:.1f} ratio {ratio_text}")
                    shown += 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

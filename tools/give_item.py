#!/usr/bin/env python3
"""Moves an item off a pd2-holy-inventory mule onto the character in the running game (docs/give.md).

    give_item.py find  <words> [--slot ring] [--limit 10]
    give_item.py give  <guid> <character> [--wear [left|right]] [--dry-run]
    give_item.py back  <guid> [--dry-run]    a given item, worn or in the inventory, onto its mule
    give_item.py check                       what was given and has not been seen in a save yet
    give_item.py undo  <guid>                a given item that is in no save back onto its mule

The game takes the item first (src/give.c) and only then is it taken off the mule, whose file the game
never opens. The mule's file is copied before that; the last 100 copies are kept.
"""
import argparse, json, os, sqlite3, struct, sys, time
from pathlib import Path

HERE = Path(__file__).resolve()
sys.dont_write_bytecode = True
KEEP = 100


class Refused(Exception):
    pass


def folders(root):
    root = Path(root)
    f = {"game": root / "ProjectD2", "mules": root / "HolyInventoryMules", "saves": root / "Save"}
    for k, p in f.items():
        if not p.is_dir():
            raise Refused(f"no folder {p}")
    f["backups"] = f["game"] / "give-backups"
    f["journal"] = f["game"] / "give-journal.jsonl"
    return f


class Cain:
    def __init__(self, inventory, game):
        sys.path.insert(0, str(Path(inventory) / ".local" / "dependencies" / "cain"))
        from core import validate
        from core.tables import GameTables
        from gui import server
        mpq = str(game / "Live" / "pd2data.mpq")
        server.set_mpq(mpq)
        self.validate, self.server, self.table = validate, server, GameTables(mpq).stat_table()

    def walk(self, data):
        return self.server._walk_player(data, self.table)

    def record(self, data, guid):
        """The item's own bits, lying in the inventory at 0,0, with what is in its sockets."""
        off, _n, items, end = self.walk(data)
        item = next((i for i in items if i.guid == guid), None)
        if item is None:
            raise Refused(f"item {guid} is not on this mule")
        if getattr(item, "verbatim", False) or not getattr(item, "decode_ok", True):
            raise Refused("Cain could not read this item whole; it cannot be moved")
        item.pos_x = item.pos_y = item.location_id = item.equipped_id = 0
        item.panel_id = 1
        out = bytes(self.server._rebuild_player(data, self.table, [item], off, end, 1))
        size = len(out) - (len(data) - (end - off))
        record = out[off + 4:off + size]
        if record[:2] != b"JM":
            raise Refused("the item's record does not begin as one")
        return record

    def with_record(self, data, record, guid, place):
        """The file with the item's own bits added, lying in the stash at place."""
        off, count, items, end = self.walk(data)
        bits = int.from_bytes(record, "little")
        for at, n, value in ((58, 3, 0), (61, 4, 0), (65, 4, place.pos_x), (69, 4, place.pos_y), (73, 3, place.panel_id)):
            bits = bits & ~(((1 << n) - 1) << at) | value << at
        out = bytearray(data[:end] + bits.to_bytes(len(record), "little") + data[end:])
        struct.pack_into("<H", out, off + 2, count + 1)
        self.server._finalize(out)
        out = bytes(out)
        check = self.validate.validate_d2s(out, self.table)
        if not check.ok:
            raise Refused("the mule with the item is not valid: " + "; ".join(check.errors))
        _o, n, now, new_end = self.walk(out)
        if n != count + 1 or [i.guid for i in now] != [i.guid for i in items] + [guid] or new_end != end + len(record):
            raise Refused("the mule with the item does not hold what it should")
        got = now[-1]
        if (got.panel_id, got.pos_x, got.pos_y) != (place.panel_id, place.pos_x, place.pos_y):
            raise Refused("the item is not where it should be")
        return out

    def without(self, data, guid):
        off, count, items, end = self.walk(data)
        rest = [i for i in items if i.guid != guid]
        if len(rest) != len(items) - 1:
            raise Refused(f"item {guid} is on this mule {len(items) - len(rest)} times")
        out = self.server._rebuild_player(data, self.table, rest, off, end, count - 1)
        struct.pack_into("<H", out, off + 2, count - 1)
        self.server._finalize(out)
        out = bytes(out)
        check = self.validate.validate_d2s(out, self.table)
        if not check.ok:
            raise Refused("the mule without the item is not valid: " + "; ".join(check.errors))
        _o, n, left, _e = self.walk(out)
        if n != count - 1 or sorted(i.guid for i in left) != sorted(i.guid for i in rest):
            raise Refused("the mule without the item does not hold what it should")
        return out


def database(inventory):
    path = Path(inventory) / ".local" / "pd2-holy-inventory.sqlite3"
    c = sqlite3.connect(f"file:{path}?mode=ro&immutable=1", uri=True)
    c.row_factory = sqlite3.Row
    return c


SELECT = """select i.guid, i.display_name, i.quality, i.base_name, i.stats_json, i.details_json, i.width, i.height,
 i.equip_slots_csv, i.container_type, c.name as holder from item_occurrences i join characters c on c.id = i.owner_character_id"""


def find(a, f):
    q, args = SELECT + " where c.name like 'HI%'", []
    for w in a.words:
        q += " and lower(i.search_text) like ?"
        args.append(f"%{w.lower()}%")
    if a.slot:
        q += " and lower(i.equip_slots_csv) like ?"
        args.append(f"%{a.slot.lower()}%")
    rows = database(a.inventory).execute(q, args).fetchall()
    print(f"{len(rows)} found")
    for r in rows[:a.limit]:
        need = json.loads(r["details_json"] or "{}").get("requiredLevel")
        print(f'{r["guid"]}  {r["display_name"]} ({r["base_name"]}), on {r["holder"]}, level {need}: ' + "; ".join(json.loads(r["stats_json"])))


def write_through(path, data):
    with open(path, "r+b") as h:
        h.write(data)
        h.truncate()
        h.flush()
        os.fsync(h.fileno())
    if path.read_bytes() != data:
        raise Refused(f"{path} does not read back as written")


def keep_copy(f, mule, data):
    f["backups"].mkdir(exist_ok=True)
    copy = f["backups"] / f'{time.strftime("%Y%m%d-%H%M%S")}-{time.time_ns() % 1000000:06d}-{mule.name}'
    copy.write_bytes(data)
    if copy.read_bytes() != data:
        raise Refused("the copy of the mule could not be made")
    old = sorted(p for p in f["backups"].iterdir() if p.suffix == ".d2s")[:-KEEP]
    pending = {e["backup"] for e in journal(f) if e["state"] in ("given", "asked", "leaving", "unsure")}
    for p in old:
        if p.name in pending:
            continue
        try:
            p.unlink()
        except OSError as e:
            print(f"an old copy could not be removed: {p.name}: {e}")
            break
    return copy


def journal(f):
    last = {}
    if f["journal"].exists():
        for line in f["journal"].read_text().splitlines():
            if line.strip():
                e = json.loads(line)
                last[e["guid"]] = {**last.get(e["guid"], {}), **e}
    return list(last.values())


def note(f, **e):
    with open(f["journal"], "a") as h:
        h.write(json.dumps({**e, "at": time.strftime("%Y-%m-%d %H:%M:%S")}) + "\n")
        h.flush()
        os.fsync(h.fileno())


def answer_of(f, guid, seconds):
    path, asked = f["game"] / "give-result.txt", f["game"] / "give.txt"
    end = time.time() + seconds
    while time.time() < end:
        if path.exists():
            got = dict(l.split(" ", 1) for l in path.read_text(errors="replace").splitlines() if " " in l)
            if got.get("guid") == str(guid) and (path.read_bytes().endswith(b"end\r\n")):
                return got
        time.sleep(0.2)
    if asked.exists():
        try:
            asked.unlink()
        except OSError:
            asked.write_text("")
        return {"result": "refused", "text": "nobody answered: is the character in the game?"}
    return {"result": "unsure", "text": "the game took the question and did not answer"}


def give(a, f):
    rows = [r for r in database(a.inventory).execute(SELECT + " where i.guid = ?", (a.guid,)) if r["holder"].startswith("HI")]
    if len(rows) != 1:
        raise Refused(f"item {a.guid} is on {len(rows)} mules")
    r = rows[0]
    mule = f["mules"] / (r["holder"] + ".d2s")
    cain = Cain(a.inventory, f["game"])
    data = mule.read_bytes()
    record, after = cain.record(data, a.guid), cain.without(data, a.guid)
    wear = 0
    if a.wear:
        slots = [s for s in (r["equip_slots_csv"] or "").split(",") if s]
        if not slots:
            raise Refused("this is not worn")
        # A ring and a one-hand weapon have two places; Left and right are the icons in the
        # inventory window (user, 2026-12-25): the left icon is the character's right hand, PD2's first place.
        two = any("Ring" in s for s in slots) or len(slots) > 1
        wear = 7 if a.wear == "right" and two else 1 if a.wear == "any" and any("Ring" in s for s in slots) else 6
    order = (f'character {a.character}\r\nguid {a.guid}\r\nname {r["display_name"]}\r\nmule {mule.stem}\r\nsize {r["width"]} {r["height"]}\r\n'
             f"wear {wear}\r\nitem {record.hex()}\r\nend\r\n")
    print(f'{r["display_name"]} from {mule.name}: {len(record)} bytes, mule {len(data)} -> {len(after)} bytes')
    if a.dry_run:
        print(order)
        return
    copy = keep_copy(f, mule, data)
    result = f["game"] / "give-result.txt"
    if result.exists():
        result.write_text("")
    note(f, guid=a.guid, state="asked", name=r["display_name"], mule=mule.name, character=a.character, backup=copy.name)
    part = f["game"] / "give.part"
    part.write_text(order, newline="")
    os.replace(part, f["game"] / "give.txt")
    got = answer_of(f, a.guid, a.seconds)
    print(f'the game: {got["result"]}: {got["text"]}')
    if got["result"] != "given":
        note(f, guid=a.guid, state=got["result"])
        if got["result"] == "unsure":
            print("THE MULE KEEPS THE ITEM; look whether the character has it too")
        return 1
    if mule.read_bytes() != data:
        note(f, guid=a.guid, state="unsure")
        raise Refused("the mule changed meanwhile: it still has the item, and so has the character")
    write_through(mule, after)
    note(f, guid=a.guid, state="given")
    print(f"taken off {mule.name}; copy: {copy.name}")


def ask(a, f, order, guid):
    result = f["game"] / "give-result.txt"
    if result.exists():
        result.write_text("")
    part = f["game"] / "give.part"
    part.write_text(order, newline="")
    os.replace(part, f["game"] / "give.txt")
    return answer_of(f, guid, a.seconds)


def say(f, text):
    """A line on the game's screen; if nobody reads it, no harm."""
    part = f["game"] / "give.part"
    part.write_text(f"say {text[:90]}\r\nend\r\n", newline="")
    os.replace(part, f["game"] / "give.txt")


def back(a, f):
    """The game is asked for the record twice: to see that the mule can hold it, then for the item itself."""
    e = next((e for e in journal(f) if e["guid"] == a.guid), None)
    if a.into:
        # Not an item that was given (a corruption can leave another item): into the place a given one left.
        left = next((e for e in journal(f) if e["guid"] == a.into), None)
        if e or not left or left["state"] not in ("given", "saved"):
            raise Refused("--into wants an item that was given, for one that was not")
        e = {**left, "name": a.name}
    if not e or e["state"] not in ("given", "saved"):
        raise Refused("it is not an item that was given")
    cain = Cain(a.inventory, f["game"])
    mule = f["mules"] / e["mule"]
    data = mule.read_bytes()
    place = next(i for i in cain.walk((f["backups"] / e["backup"]).read_bytes())[2] if i.guid == (a.into or a.guid))
    if any(i.guid == a.guid for i in cain.walk(data)[2]):
        raise Refused(f"{mule.name} has it already")
    size = database(a.inventory).execute("select width, height from item_occurrences where guid = ?", (a.into or a.guid,)).fetchone()
    if a.into and not size:
        size = {"width": a.size[0], "height": a.size[1]}
    if not size:
        raise Refused("its size is not known: the inventory's index no longer has it")
    order = f'character {e["character"]}\r\nguid {a.guid}\r\nname {e["name"]}\r\nsize {size["width"]} {size["height"]}\r\ntake %s\r\nend\r\n'
    got = ask(a, f, order % "look", a.guid)
    print(f'the game: {got["result"]}: {got["text"]}')
    if got["result"] != "seen":
        return 1
    record = bytes.fromhex(got["item"])
    was = cain.record((f["backups"] / e["backup"]).read_bytes(), a.into or a.guid)
    print("the record: " + ("the same but for its place" if differ(was, record) == 0 else f"{len(was)} -> {len(record)} bytes, {differ(was, record)} bits other\n  {was.hex()}\n  {record.hex()}"))
    after = cain.with_record(data, record, a.guid, place)
    print(f"{mule.name}: {len(data)} -> {len(after)} bytes, at ({place.pos_x},{place.pos_y})")
    if a.dry_run:
        return
    copy = keep_copy(f, mule, data)
    note(f, guid=a.guid, state="leaving", record=record.hex(), copy=copy.name, name=e["name"], mule=mule.name, character=e["character"], backup=e["backup"])
    got = ask(a, f, order % "out", a.guid)
    print(f'the game: {got["result"]}: {got["text"]}')
    if got["result"] != "taken":
        note(f, guid=a.guid, state=e["state"] if got["result"] == "refused" else "unsure")
        return 1
    if bytes.fromhex(got["item"]) != record:
        record = bytes.fromhex(got["item"])
        note(f, guid=a.guid, state="leaving", record=record.hex())
        after = cain.with_record(data, record, a.guid, place)
    if mule.read_bytes() != data:
        data = mule.read_bytes()
        after = cain.with_record(data, record, a.guid, place)
    write_through(mule, after)
    note(f, guid=a.guid, state="back")
    say(f, f'{e["name"]}: inventory -> mule {mule.stem}')
    print(f"on {mule.name} again; copy: {copy.name}")


def differ(a, b):
    """How many bits are not alike, the place (58..75) aside."""
    mask = ~(((1 << 18) - 1) << 58)
    return bin((int.from_bytes(a, "little") ^ int.from_bytes(b, "little")) & mask).count("1")


def holders(a, f, cain, guid):
    """The saves that have the item: every character's file, and by its number alone the shared stash."""
    out = []
    for p in list(f["saves"].glob("*.d2s")):
        try:
            if any(i.guid == guid for i in cain.walk(p.read_bytes())[2]):
                out.append(p.name)
        except Exception as e:  # noqa: BLE001 -- one bad save must not hide the others
            print(f"{p.name} could not be read: {e}")
    from core import stash
    for p in f["saves"].glob("pd2_shared*.stash"):
        if any(i.guid == guid for i in stash.parse_stash(p.read_bytes(), cain.table).flat_list.items):
            out.append(p.name)
    return out


def check(a, f):
    cain = Cain(a.inventory, f["game"])
    for e in journal(f):
        if e["state"] not in ("given", "unsure", "asked", "leaving"):
            continue
        where = holders(a, f, cain, e["guid"])
        on_mule = any(i.guid == e["guid"] for i in cain.walk((f["mules"] / e["mule"]).read_bytes())[2])
        print(f'{e["guid"]} {e["name"]}: {e["state"]}, in {where or "no save yet"}{", STILL ON " + e["mule"] if on_mule else ""}')
        if where and not on_mule and e["state"] == "given":
            note(f, guid=e["guid"], state="saved")


def undo(a, f):
    e = next((e for e in journal(f) if e["guid"] == a.guid), None)
    if not e:
        raise Refused("it was never given")
    cain = Cain(a.inventory, f["game"])
    where = holders(a, f, cain, a.guid)
    if where:
        raise Refused(f"it is in {where}")
    mule, copy = f["mules"] / e["mule"], f["backups"] / e["backup"]
    before, now = copy.read_bytes(), mule.read_bytes()
    if cain.without(before, a.guid) != now:
        raise Refused("the mule has changed since: put it back by hand from " + copy.name)
    write_through(mule, before)
    note(f, guid=a.guid, state="undone")
    print(f'{e["name"]} is on {mule.name} again')


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--root", default=str(HERE.parents[2]), help="the Diablo II folder (Save, ProjectD2, HolyInventoryMules)")
    p.add_argument("--inventory", default=str(HERE.parents[2] / "pd2-holy-inventory"))
    s = p.add_subparsers(dest="do", required=True)
    q = s.add_parser("find"); q.add_argument("words", nargs="+"); q.add_argument("--slot"); q.add_argument("--limit", type=int, default=10)
    q = s.add_parser("give"); q.add_argument("guid", type=int); q.add_argument("character")
    q.add_argument("--wear", nargs="?", const="any", choices=["any", "left", "right"]); q.add_argument("--dry-run", action="store_true")
    q.add_argument("--seconds", type=float, default=20)
    q = s.add_parser("back"); q.add_argument("guid", type=int); q.add_argument("--dry-run", action="store_true")
    q.add_argument("--seconds", type=float, default=20)
    q.add_argument("--into", type=int, help="the place this given item left"); q.add_argument("--name", default="an item")
    q.add_argument("--size", type=int, nargs=2, default=(2, 4), help="its cells, with --into")
    s.add_parser("check")
    q = s.add_parser("undo"); q.add_argument("guid", type=int)
    a = p.parse_args()
    try:
        return {"find": find, "give": give, "back": back, "check": check, "undo": undo}[a.do](a, folders(a.root)) or 0
    except Refused as e:
        print(f"refused: {e}")
        return 1


if __name__ == "__main__":
    sys.exit(main())

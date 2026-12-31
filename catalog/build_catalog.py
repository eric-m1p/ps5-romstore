#!/usr/bin/env python3
"""Build the ROM Store catalog from Internet Archive item metadata.

The catalog is static JSON meant to be served from GitHub (raw or Pages).
No ROM bytes are stored here: each entry is metadata plus the
https://archive.org/download/<item>/<file> URL the console fetches from.

Box art is matched against the libretro-thumbnails file list for each system
(thumbnails.libretro.com listing, cached in catalog/.cache/) and stored as the
image's stem in the entry; the app builds the raw.githubusercontent URL.

Usage:
    python3 catalog/build_catalog.py            # uses cached metadata if present
    python3 catalog/build_catalog.py --refresh  # re-fetches every item

Output:
    catalog/index.json          platforms, counts, sources, featured picks
    catalog/<platform>.json     one file per platform:
                                [title, file, size, md5, region, cover, sha1, group, variant]
                                then, when needed: the source item (10th value) when the
                                platform is spread over several Internet Archive items
                                ("sources"; "" otherwise), and the disc number (11th value)
                                for multi-disc releases. All discs of a release share its
                                variant label; the app downloads them together and writes an
                                .m3u playlist.

Betas, prototypes, demos (and samples, kiosk and preview builds) are left out. The
remaining files are grouped by title: `group` numbers the title within the file and
`variant` labels each file in the app's region dropdown ("USA", "Japan",
"USA · Virtual Console"); per label only the best revision is kept.

Shrink guard: if a platform loses more than --max-drop of its files (or its covers)
compared with the catalog already on disk, nothing is written and the script exits
with status 3 (details in catalog/.cache/guard.txt). The weekly workflow then opens a
pull request instead of publishing. --allow-drop skips the check.

The app verifies every download against the archive SHA-1 carried here and rejects
rows whose file name, hashes or size do not pass the same checks as SAFE_NAME below.
"""

import argparse
import datetime
import html
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

ROOT = os.path.dirname(os.path.abspath(__file__))
CACHE = os.path.join(ROOT, ".cache")
THUMBS = "https://thumbnails.libretro.com/"
TREES = "https://api.github.com/repos/libretro-thumbnails/"

# id -> platform definition. Each source item was verified live on
# Internet Archive (not is_dark) with per-title .zip/.7z files at its root.
PLATFORMS = [
    {
        "id": "nes",
        "name": "Nintendo Entertainment System",
        "short": "NES",
        "system": "Nintendo_-_Nintendo_Entertainment_System",
        "exts": (".zip", ".7z"),
        "source": "No-Intro_NES",
    },
    {
        "id": "snes",
        "name": "Super Nintendo",
        "short": "SNES",
        "system": "Nintendo_-_Super_Nintendo_Entertainment_System",
        "exts": (".zip", ".7z"),
        "source": "No-Intro_Super_Nintendo_SNES",
    },
    {
        "id": "genesis",
        "name": "SEGA Genesis / Mega Drive",
        "short": "Genesis",
        "system": "Sega_-_Mega_Drive_-_Genesis",
        "exts": (".zip", ".7z"),
        "source": "nointro.md",
    },
    {
        "id": "gb",
        "name": "Game Boy",
        "short": "GB",
        "system": "Nintendo_-_Game_Boy",
        "exts": (".zip", ".7z"),
        "source": "No-Intro_GB",
    },
    {
        "id": "gba",
        "name": "Game Boy Advance",
        "short": "GBA",
        "system": "Nintendo_-_Game_Boy_Advance",
        "exts": (".zip", ".7z"),
        "source": "No-Intro_GBA",
    },
    {
        "id": "n64",
        "name": "Nintendo 64",
        "short": "N64",
        "system": "Nintendo_-_Nintendo_64",
        "exts": (".zip", ".7z"),
        "source": "ef_nintendo_64_no-intro_2024-02-10",
    },
    {
        # Redump CHD set on Internet Archive, split over per-letter items: one .chd per disc, no
        # extraction (the store keeps the image as is). "#" and "A-Z" live in differently named
        # items. The letter N item (psx-chd-roms-n) is login-restricted on archive.org (HTTP 401
        # without an account), so it is left out; the single-item USA CHD set
        # download (PS1_US_CHD_Arquivista) is login-restricted the same way. An optional
        # source fills that gap once the mirror workflow (mirror-ps1-n-usa.yml) has copied
        # the item's USA discs into the open item psx-chd-roms-n-usa.
        "id": "ps1",
        "name": "PlayStation",
        "short": "PS1",
        "system": "Sony_-_PlayStation",
        "exts": (".chd",),
        "sources": [
            "psxchd1", "psxchda",
            "psx-chd-roms-b", "psx-chd-roms-c", "psx-chd-roms-d", "psx-chd-roms-e",
            "psx-chd-roms-f", "psx-chd-roms-g", "psx-chd-roms-h", "psx-chd-roms-i",
            "jikuu-tantei-dd-maboroshi-no-lorelei-japan-disc-2-rev-1",
            "psx-chd-roms-k", "psx-chd-roms-l", "psx-chd-roms-m",
            "psx-chd-roms-o", "psx-chd-roms-p", "psx-chd-roms-q", "psx-chd-roms-r",
            "psx-chd-roms-s", "twisted-metal-4-usa", "um-jammer-lammy-europe-en-fr-de-es-it",
            "psx-chd-roms-u-z",
            {"id": "psx-chd-roms-n-usa", "optional": True},
        ],
        "source": {
            "id": "psx-chd-roms",
            "title": "PSX CHD ROMS (#, A-M, O-Z) - Redump CHD on Internet Archive",
            "url": "https://archive.org/search?query=%22PSX%20CHD%20ROMS%22",
        },
    },
    {
        # Redump USA DVD-CHD set on Internet Archive, split over per-letter items
        # (one .chd per disc, no extraction; PS2 CHDs are compressible DVDs, ~1-4 GB each).
        # The series mixes open and login-restricted letters: part-0, B, C, E, F, G (g_202207),
        # H, I, J, K, L, P, Q, X, Z answer anonymous GETs; parts A, D, M, N, O, R, S, T, U, V, W, Y
        # are in the `loggedin` collection (HTTP 401 without an account). The gated letters stay
        # in the catalog (metadata lists them) and work once a mirror copies them to open items.
        "id": "ps2",
        "name": "PlayStation 2",
        "short": "PS2",
        "system": "Sony_-_PlayStation_2",
        "exts": (".chd",),
        "sources": [
            "ps2-redump-usa-chd-part-0", "ps2-redump-usa-chd-part-0_202607",
            "ps2-redump-usa-chd-part-A", "ps2-redump-usa-chd-part-B",
            "ps2-redump-usa-chd-part-C", "ps2-redump-usa-chd-part-D",
            "ps2-redump-usa-chd-part-E", "ps2-redump-usa-chd-part-F",
            "ps2-redump-usa-chd-part-g_202207", "ps2-redump-usa-chd-part-H",
            "ps2-redump-usa-chd-part-I", "ps2-redump-usa-chd-part-J",
            "ps2-redump-usa-chd-part-K", "ps2-redump-usa-chd-part-L",
            "ps2-redump-usa-chd-part-M", "ps2-redump-usa-chd-part-N",
            "ps2-redump-usa-chd-part-O", "ps2-redump-usa-chd-part-P",
            "ps2-redump-usa-chd-part-Q", "ps2-redump-usa-chd-part-R",
            "ps2-redump-usa-chd-part-S", "ps2-redump-usa-chd-part-T",
            "ps2-redump-usa-chd-part-U", "ps2-redump-usa-chd-part-V",
            "ps2-redump-usa-chd-part-W", "ps2-redump-usa-chd-part-X",
            "ps2-redump-usa-chd-part-Y", "ps2-redump-usa-chd-part-Z",
        ],
        "source": {
            "id": "ps2-redump-usa-chd",
            "title": "ps2 redump usa chd parts (#, A-Z) - Redump CHD on Internet Archive",
            "url": "https://archive.org/search?query=%22ps2%20redump%20usa%20chd%22",
        },
    },
]

REGION_WORDS = {
    "USA", "Europe", "Japan", "World", "Asia", "Brazil", "Korea", "China",
    "Taiwan", "Australia", "France", "Germany", "Spain", "Italy",
    "Netherlands", "Sweden", "Russia", "Canada", "UK", "Hong Kong",
    "Scandinavia", "Denmark", "Norway", "Finland", "Mexico", "Portugal",
}
REGION_RANK = {"USA": 0, "World": 1, "Europe": 2, "Japan": 3}
# Some sets abbreviate the region tag ("(US)", "(JP)", "(EU)").
REGION_ALIAS = {"US": "USA", "JP": "Japan", "EU": "Europe"}
# Multi-disc sets name their files "Title (US) - CD1.chd"; the suffix is a variant label.
DISC_RE = re.compile(r"\s+-\s+CD(\d+)$", re.IGNORECASE)


def split_disc(stem):
    """(stem without the " - CDn" suffix, "Disc n" or "")."""
    match = DISC_RE.search(stem)
    if not match:
        return stem, ""
    return stem[: match.start()].rstrip(), "Disc " + str(int(match.group(1)))

TAG_RE = re.compile(r"\s*\(([^()]*)\)")
BRACKET_RE = re.compile(r"\s*\[[^\[\]]*\]")
ARTICLE_RE = re.compile(r"^(.*), (The|A|An)$")
# Must match the app's check (app/lib/catalog.js): one path segment, no control
# characters, no backslash, not hidden, a .zip/.7z archive or a .chd disc image.
SAFE_NAME = re.compile(r"^(?!\.)[^/\\\x00-\x1f\x7f]{1,200}\.(zip|7z|chd)$", re.IGNORECASE)
HEX = {32: re.compile(r"^[0-9a-f]{32}$"), 40: re.compile(r"^[0-9a-f]{40}$")}
HIDDEN_TAG = re.compile(r"\b(Beta|Proto|Prototype|Demo|Sample|Sampler|Kiosk|Preview|Previews|Taikenban)\b", re.IGNORECASE)
DISC_TAG = re.compile(r"^Disc (\d+)$", re.IGNORECASE)
# Demo discs named as such ("Official U.S. PlayStation Magazine Demo Disc 12", "... Taikenban").
# "Demo" is case-sensitive and not after "Doko": "Doko Demo Issho" and "Ohitorisama demo
# Utemasu!" are games (Japanese "dokodemo", "demo").
TITLE_HIDDEN = re.compile(r"(?i:\b(?:Sampler|Previews|Taikenban|Trial Version)\b)|(?<!Doko )\bDemo\b")
LANGUAGE_TAG = re.compile(r"^[A-Z][a-z](,[A-Z][a-z])*$")
REVISION_TAG = re.compile(r"^(?:Rev ([0-9A-Z.]+)|v(\d+(?:\.\d+)*))$")
ALT_TAG = re.compile(r"^Alt( \d+)?$")
EXIT_NEEDS_REVIEW = 3

# Curated home-shelf picks: notable titles per platform (substring match on the
# catalog title). Entries without cover art or a preferred region are skipped.
CURATED = {
    "nes": [
        "Super Mario Bros. 3", "The Legend of Zelda", "Metroid", "Contra", "Mega Man 2",
        "Castlevania III", "Punch-Out", "Kirby's Adventure", "Excitebike", "DuckTales",
        "Ninja Gaiden", "Tetris", "River City Ransom", "Dr. Mario", "Blaster Master",
    ],
    "snes": [
        "Super Mario World", "Super Metroid", "The Legend of Zelda - A Link to the Past",
        "Chrono Trigger", "Final Fantasy III", "Super Castlevania IV", "Mega Man X",
        "Donkey Kong Country", "Secret of Mana", "Super Mario Kart", "EarthBound",
        "Yoshi's Island", "F-Zero", "Super Mario RPG", "Contra III",
    ],
    "genesis": [
        "Sonic The Hedgehog", "Streets of Rage 2", "Gunstar Heroes", "Phantasy Star IV",
        "Shining Force", "Golden Axe", "Castlevania - Bloodlines", "Mega Man - The Wily Wars",
        "Comix Zone", "Beyond Oasis", "Rocket Knight Adventures", "ToeJam & Earl",
        "Vectorman", "Ristar", "Shinobi III",
    ],
    "gb": [
        "Tetris", "Super Mario Land", "The Legend of Zelda - Link's Awakening", "Metroid II",
        "Kirby's Dream Land", "Donkey Kong", "Pokemon Red", "Pokemon Blue", "Wario Land",
        "Castlevania - The Adventure", "Mega Man - Dr. Wily's Revenge", "Final Fantasy Adventure",
    ],
    "gba": [
        "Pokemon FireRed", "Pokemon Emerald", "The Legend of Zelda - The Minish Cap",
        "Metroid Fusion", "Metroid - Zero Mission", "Mario Kart - Super Circuit",
        "Golden Sun", "Fire Emblem", "Advance Wars", "Castlevania - Aria of Sorrow",
        "Mega Man Battle Network", "Mother 3", "Final Fantasy Tactics Advance",
    ],
    "n64": [
        "Super Mario 64", "The Legend of Zelda - Ocarina of Time", "GoldenEye 007",
        "Mario Kart 64", "Star Fox 64", "Super Smash Bros.", "Banjo-Kazooie", "Perfect Dark",
        "The Legend of Zelda - Majora's Mask", "Conker's Bad Fur Day", "Paper Mario", "F-Zero X",
    ],
    "ps1": [
        "Final Fantasy VII", "Metal Gear Solid", "Castlevania - Symphony of the Night",
        "Resident Evil 2", "Gran Turismo", "Crash Bandicoot", "Spyro the Dragon", "Tekken 3",
        "Silent Hill", "Chrono Cross", "Final Fantasy Tactics", "Tony Hawk's Pro Skater 2",
    ],
    "ps2": [
        "Grand Theft Auto - San Andreas", "Grand Theft Auto III", "Metal Gear Solid 2",
        "Metal Gear Solid 3", "Shadow of the Colossus", "God of War", "Gran Turismo 4",
        "Final Fantasy X", "Kingdom Hearts", "Resident Evil 4", "Silent Hill 2",
        "Devil May Cry", "Ico", "Okami", "Persona 4", "Tekken 5", "Ratchet & Clank",
        "Jak and Daxter", "Sly Cooper", "Guitar Hero",
    ],
}


def fetch_metadata(identifier, refresh=False):
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, identifier + ".json")
    if os.path.exists(path) and not refresh:
        with open(path, encoding="utf-8") as handle:
            return json.load(handle)
    url = "https://archive.org/metadata/" + urllib.parse.quote(identifier)
    request = urllib.request.Request(url, headers={"User-Agent": "ps5-romstore-catalog/1.0"})
    last_error = None
    for attempt in range(3):
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                payload = json.loads(response.read().decode("utf-8"))
            break
        except (urllib.error.URLError, TimeoutError, OSError) as error:
            last_error = error
            time.sleep(2 * (attempt + 1))
    else:
        raise SystemExit(f"metadata fetch failed for {identifier}: {last_error}")
    if not payload.get("files"):
        raise SystemExit(f"{identifier}: no metadata/files (item dark or missing)")
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(payload, handle)
    return payload


def fetch_thumbs(platform, refresh=False):
    """Map of Named_Boxarts stem -> stem of the real PNG file, cached.

    The GitHub tree API is the authoritative list (the libretro CDN's directory
    listing is stale: it lacks titles the repository has). Falls back to the
    CDN listing if the API is unreachable or rate limited.

    Many entries in the repository are git symlinks (e.g. regional aliases like
    "Foo (USA, Europe).png" -> "Foo (USA).png"). GitHub raw and jsDelivr serve a
    symlink as its target-path text, not an image, so those stems are resolved
    here to the file that actually holds the PNG.
    """
    os.makedirs(CACHE, exist_ok=True)
    path = os.path.join(CACHE, "thumbs-" + platform["id"] + ".json")
    if os.path.exists(path) and not refresh:
        with open(path, encoding="utf-8") as handle:
            cached = json.load(handle)
        if isinstance(cached, dict) and cached.get("v") == 2:
            return cached["map"]
    mapping = _thumbs_from_github(platform)
    if not mapping:
        mapping = _thumbs_from_cdn(platform)
    if not mapping:
        print(f"warning: no thumbnail list for {platform['id']}", file=sys.stderr)
        return {}
    with open(path, "w", encoding="utf-8") as handle:
        json.dump({"v": 2, "map": mapping}, handle)
    return mapping


def _get(url, timeout=120):
    headers = {"User-Agent": "ps5-romstore-catalog/1.0"}
    token = os.environ.get("GITHUB_TOKEN")
    if token:
        headers["Authorization"] = "Bearer " + token
    request = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(request, timeout=timeout) as response:
        return json.loads(response.read().decode("utf-8"))


RAW = "https://raw.githubusercontent.com/libretro-thumbnails/"


def _symlink_targets(system, stems, workers=24):
    """Target stems of Named_Boxarts symlinks (raw serves the link text as the body)."""
    from concurrent.futures import ThreadPoolExecutor

    def one(stem):
        url = RAW + system + "/master/Named_Boxarts/" + urllib.parse.quote(stem) + ".png"
        request = urllib.request.Request(url, headers={"User-Agent": "ps5-romstore-catalog/1.0"})
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                body = response.read(4096).decode("utf-8", "replace").strip()
        except (urllib.error.URLError, TimeoutError, OSError):
            return stem, None
        if not body or body.startswith("<") or len(body) > 400 or not body.lower().endswith(".png"):
            return stem, None
        return stem, body[:-4]

    targets = {}
    with ThreadPoolExecutor(workers) as pool:
        for stem, target in pool.map(one, stems):
            if target and target != stem:
                targets[stem] = target
    return targets


def _thumbs_from_github(platform):
    url = TREES + platform["system"] + "/git/trees/master?recursive=1"
    try:
        payload = _get(url)
    except (urllib.error.URLError, TimeoutError, OSError, ValueError) as error:
        print(f"note: GitHub tree failed for {platform['id']}: {error}", file=sys.stderr)
        return {}
    prefix = "Named_Boxarts/"
    regular = []
    links = []
    for item in payload.get("tree", []):
        path = item.get("path", "")
        if path.startswith(prefix) and path.lower().endswith(".png") and "/" not in path[len(prefix):]:
            stem = path[len(prefix):-4]
            if item.get("mode") == "120000":
                links.append(stem)
            else:
                regular.append(stem)
    mapping = {stem: stem for stem in regular}
    if links:
        targets = _symlink_targets(platform["system"], links)
        for stem in links:
            current = stem
            seen = set()
            while current in targets and current not in seen:
                seen.add(current)
                current = targets[current]
            if current in mapping:
                mapping[stem] = current
        print(f"note: {platform['id']}: {len(links)} symlinked cover names resolved "
              f"({sum(1 for s in links if s in mapping)} usable)", file=sys.stderr)
    return mapping


def _thumbs_from_cdn(platform):
    folder = platform["system"].replace("_", " ")
    url = THUMBS + urllib.parse.quote(folder) + "/Named_Boxarts/"
    request = urllib.request.Request(url, headers={"User-Agent": "ps5-romstore-catalog/1.0"})
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            body = response.read().decode("utf-8", "replace")
    except (urllib.error.URLError, TimeoutError, OSError):
        return []
    stems = []
    for href in re.findall(r'href="([^"]+)"', body):
        name = urllib.parse.unquote(html.unescape(href))
        if name.startswith("../") or "/" in name or not name.lower().endswith(".png"):
            continue
        stems.append(name[:-4])
    return {stem: stem for stem in stems}


def parse_name(filename):
    """No-Intro style name -> (display title, region)."""
    stem = filename
    for ext in (".zip", ".7z", ".chd"):
        if stem.lower().endswith(ext):
            stem = stem[: -len(ext)]
            break
    stem = split_disc(stem)[0]
    region = ""
    for group in TAG_RE.findall(stem):
        parts = [REGION_ALIAS.get(part.strip(), part.strip()) for part in group.split(",")]
        if any(part in REGION_WORDS for part in parts):
            if not region:
                region = ", ".join(parts)
    title = TAG_RE.sub("", stem).strip() or stem
    match = ARTICLE_RE.match(title)
    if match:
        title = f"{match.group(2)} {match.group(1)}"
    return title, region


def classify(filename):
    """-> (hidden, variant label, preference key: lower is better within one label, disc number or 0)."""
    stem = re.sub(r"\.(zip|7z|chd)$", "", filename, flags=re.IGNORECASE)
    region, extras, revision, alt = "", [], (), 0
    stem, disc = split_disc(stem)
    for tag in TAG_RE.findall(stem):
        tag = tag.strip()
        if HIDDEN_TAG.search(tag):
            return True, "", (), 0
        if DISC_TAG.match(tag):
            disc = disc or "Disc " + str(int(DISC_TAG.match(tag).group(1)))
            continue
        # Redump names a disc after its number: "(Disc 2) (NOD)", "(Disc 2) (Claire-hen)".
        # That name belongs to the disc, not the release, so it stays out of the label;
        # revisions after it still count.
        if disc and not REVISION_TAG.match(tag):
            continue
        parts = [REGION_ALIAS.get(part.strip(), part.strip()) for part in tag.split(",")]
        if not region and any(part in REGION_WORDS for part in parts):
            region = ", ".join(parts)
        elif LANGUAGE_TAG.match(tag):
            continue
        elif REVISION_TAG.match(tag):
            match = REVISION_TAG.match(tag)
            raw = match.group(1) or match.group(2)
            revision = tuple(int(x) if x.isdigit() else ord(x) - 55 for x in re.split(r"[.]", raw) if x)
        elif ALT_TAG.match(tag):
            alt = 1
        else:
            extras.append(tag)
    label = (region or "Other") + ("" if not extras else " · " + ", ".join(extras))
    return False, label, (alt, tuple(-x for x in revision) or (1,)), int(disc.split()[-1]) if disc else 0


def label_rank(label):
    """Dropdown order: USA first, then World, Europe, Japan, the rest; plain releases before extras."""
    region, _, extras = label.partition(" · ")
    first = region.split(", ")[0]
    return ({"USA": 0, "World": 1, "Europe": 2, "Japan": 3}.get(first, 4), bool(extras), label.lower())


def old_counts(path):
    """(files, covered) of the catalog already on disk, or None."""
    try:
        with open(path, encoding="utf-8") as handle:
            rows = json.load(handle)["games"]
    except (OSError, ValueError, KeyError):
        return None
    return len(rows), sum(1 for row in rows if len(row) > 5 and row[5])


def match_keys(stem):
    """Normalized lookup keys for a name or thumbnail stem."""
    clean = split_disc(BRACKET_RE.sub("", stem))[0]
    base = TAG_RE.sub("", clean).strip().lower()
    base = re.sub(r"&", "and", base)
    base = re.sub(r"[^a-z0-9]+", "", base)
    regions = []
    for group in TAG_RE.findall(clean):
        for part in group.split(","):
            part = REGION_ALIAS.get(part.strip(), part.strip())
            if part in REGION_WORDS:
                regions.append(part)
    return base, tuple(regions)


def build_thumb_index(stems):
    exact = {}
    by_pair = {}
    by_base = {}
    for stem in stems:
        base, regions = match_keys(stem)
        if not base:
            continue
        exact.setdefault(stem, stem)
        by_pair.setdefault((base, regions), []).append(stem)
        by_base.setdefault(base, []).append((stem, regions))
    return exact, by_pair, by_base


def region_rank(regions):
    return min((REGION_RANK.get(region, 9) for region in regions), default=9)


def find_cover(stem, index):
    exact, by_pair, by_base = index
    if stem in exact:
        return exact[stem]
    base, regions = match_keys(stem)
    if not base:
        return ""
    candidates = by_pair.get((base, regions))
    if candidates:
        return sorted(candidates, key=lambda item: ("[" in item, len(item)))[0]
    candidates = by_base.get(base)
    if candidates:
        usable = [item for item in candidates if not re.search(r"\[[^\]]*\]", item[0])] or candidates
        return sorted(usable, key=lambda item: (region_rank(item[1]), len(item[0])))[0][0]
    return ""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--refresh", action="store_true", help="ignore cached metadata and thumbnails")
    parser.add_argument("--max-drop", type=float, default=0.10,
                        help="largest allowed loss of files or covers per platform (fraction, default 0.10)")
    parser.add_argument("--allow-drop", action="store_true", help="write even when the shrink guard trips")
    args = parser.parse_args()
    outputs = {}
    guard = []

    index = {"schema": 3, "platforms": []}
    featured = []
    total_games = 0
    total_bytes = 0

    for platform in PLATFORMS:
        multi = "sources" in platform
        specs = platform["sources"] if multi else [platform["source"]]
        identifiers = [spec["id"] if isinstance(spec, dict) else spec for spec in specs]
        optional = {spec["id"] for spec in specs if isinstance(spec, dict) and spec.get("optional")}
        stems = fetch_thumbs(platform, refresh=args.refresh)
        thumb_index = build_thumb_index(list(stems))
        entries = []
        payload = None
        for identifier in identifiers:
            try:
                payload = fetch_metadata(identifier, refresh=args.refresh)
            except SystemExit as error:
                if identifier in optional:
                    print(f"note: {platform['id']}: optional source {identifier} skipped ({error})",
                          file=sys.stderr)
                    continue
                raise
            for item in payload.get("files", []):
                name = item.get("name", "")
                if not name or name.startswith("_") or "/" in name:
                    continue
                if not name.lower().endswith(platform["exts"]):
                    continue
                if not SAFE_NAME.match(name):
                    print(f"skip {identifier}: unsafe file name {name!r}", file=sys.stderr)
                    continue
                try:
                    size = int(item.get("size", 0))
                except (TypeError, ValueError):
                    continue
                md5 = str(item.get("md5", "")).lower()
                sha1 = str(item.get("sha1", "")).lower()
                if size <= 0 or not HEX[32].match(md5) or not HEX[40].match(sha1):
                    continue
                hidden, label, preference, disc = classify(name)
                if hidden:
                    continue
                title, region = parse_name(name)
                if TITLE_HIDDEN.search(title):
                    continue
                file_stem = name.rsplit(".", 1)[0]
                found = find_cover(file_stem, thumb_index) if stems else ""
                cover = stems.get(found, found) if found else ""
                entries.append(([title, name, size, md5, region, cover, sha1], label, preference, identifier, disc))
        if not entries:
            raise SystemExit(f"{identifiers[0]}: no ROM archives found")
        # One file per (title, variant label, disc): no Alt, newest revision, has cover, shortest name.
        best = {}
        for row, label, preference, item_id, disc in entries:
            key = (row[0].lower(), label, disc)
            rank = (preference, not row[5], len(row[1]))
            if key not in best or rank < best[key][0]:
                best[key] = (rank, row, label, item_id)
        # A multi-disc release must have every disc, numbered 1..N; drop incomplete sets.
        discs = {}
        for title_key, label, disc in best:
            discs.setdefault((title_key, label), []).append(disc)
        for (title_key, label), numbers in discs.items():
            if 0 in numbers and len(numbers) > 1:
                # A single-disc edition next to a multi-disc one under the same label (usually a
                # limited edition with a bonus disc): keep the standard single disc.
                for disc in numbers:
                    if disc:
                        del best[(title_key, label, disc)]
                continue
            if numbers != [0] and sorted(numbers) != list(range(1, len(numbers) + 1)):
                print(f"skip {platform['id']}: incomplete disc set {title_key!r} [{label}] discs {sorted(numbers)}", file=sys.stderr)
                for disc in numbers:
                    del best[(title_key, label, disc)]
        titles = sorted({key[0] for key in best})
        group_of = {title: index for index, title in enumerate(titles)}
        entries = []
        for (title_key, label, disc), (_, row, _label, item_id) in best.items():
            row = row + [group_of[title_key], label]
            if multi or disc:
                row.append(item_id if multi else "")
            if disc:
                row.append(disc)
            entries.append(row)
        entries.sort(key=lambda entry: (entry[7], label_rank(entry[8]), entry[10] if len(entry) > 10 else 0))

        covered = sum(1 for entry in entries if entry[5])
        out_path = os.path.join(ROOT, platform["id"] + ".json")
        previous = old_counts(out_path)
        if previous:
            files_before, covered_before = previous
            for what, before, after in (("files", files_before, len(entries)), ("covers", covered_before, covered)):
                if before and after < before * (1 - args.max_drop):
                    guard.append(f"{platform['id']}: {what} {before} -> {after} ({100 * (before - after) / before:.0f}% fewer)")
        outputs[out_path] = {"schema": 3, "platform": platform["id"], "games": entries}
        size_bytes = sum(entry[2] for entry in entries)
        total_games += len(entries)
        total_bytes += size_bytes
        index["platforms"].append({
            "id": platform["id"],
            "name": platform["name"],
            "short": platform["short"],
            "system": platform["system"],
            "file": platform["id"] + ".json",
            "count": len(titles),
            "files": len(entries),
            "bytes": size_bytes,
            "covered": covered,
            "source": platform["source"] if multi else {
                "id": identifiers[0],
                "title": payload.get("metadata", {}).get("title", identifiers[0]),
                "url": "https://archive.org/details/" + identifiers[0],
            },
        })
        print(f"{platform['id']:8} {len(titles):5} titles  {len(entries):5} files  {size_bytes / 1e9:6.2f} GB  covers {covered:5} ({100 * covered / len(entries):.0f}%)")

        # Curated picks with cover art, preferred regions first.
        wanted = CURATED.get(platform["id"], [])
        picked = []
        for query in wanted:
            needle = query.lower()
            matches = [entry for entry in entries if entry[5] and needle in entry[0].lower()
                       and (len(entry) < 11 or entry[10] == 1)]
            if not matches:
                continue

            def rank(entry):
                first = entry[4].split(", ")[0] if entry[4] else ""
                return (REGION_RANK.get(first, 9), len(entry[1]))

            best = sorted(matches, key=rank)[0]
            if any(item[6] == best[5] for item in picked):
                continue
            picked.append([
                platform["id"], best[0], best[1], best[2], best[3], best[4], best[5],
                platform["system"], best[9] if multi else identifiers[0], best[6],
            ])
            if len(picked) >= 6:
                break
        featured.extend(picked)

    index["total"] = {"games": sum(p["count"] for p in index["platforms"]), "files": total_games, "bytes": total_bytes}
    index["featured"] = featured
    print(f"total    {index['total']['games']:5} titles  {total_games:5} files  {total_bytes / 1e9:6.2f} GB  featured {len(featured)}")

    if guard and not args.allow_drop:
        os.makedirs(CACHE, exist_ok=True)
        report = ("The catalog refresh shrank more than allowed; nothing was written.\n\n"
                  + "\n".join("- " + line for line in guard) + "\n")
        with open(os.path.join(CACHE, "guard.txt"), "w", encoding="utf-8") as handle:
            handle.write(report)
        print(report, file=sys.stderr)
        return EXIT_NEEDS_REVIEW

    for path, payload in outputs.items():
        with open(path, "w", encoding="utf-8") as handle:
            json.dump(payload, handle, ensure_ascii=False, separators=(",", ":"))
    # Keep the old timestamp when nothing else changed, so an idle week makes no commit.
    index_path = os.path.join(ROOT, "index.json")
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    try:
        with open(index_path, encoding="utf-8") as handle:
            old = json.load(handle)
        if {k: v for k, v in old.items() if k != "generated"} == {k: v for k, v in index.items() if k != "generated"}:
            stamp = old.get("generated", stamp)
    except (OSError, ValueError):
        pass
    index = {"schema": index["schema"], "generated": stamp, **{k: v for k, v in index.items() if k != "schema"}}
    with open(index_path, "w", encoding="utf-8") as handle:
        json.dump(index, handle, indent=1)
        handle.write("\n")
    return 0


if __name__ == "__main__":
    sys.exit(main())

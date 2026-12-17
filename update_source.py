#!/usr/bin/env python3
"""Add a published VaultOS release to an AltStore/SideStore source (apps.json).

Usage: update_source.py <release-tag>
Environment: RELEASE_TAG (if no argument), SOURCE_FILE (default apps.json),
GITHUB_TOKEN / GH_TOKEN (optional; sent only to api.github.com).

Safe to re-run for an older tag (the manual retry path): the version entry is
refreshed in place, but the app's top-level download fields only ever move
forward, so a retry can never offer AltStore users a downgrade.
"""

import json
import os
import re
import stat
import sys
import tempfile
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone

REPOSITORY = "shplash/vaultos"
ASSET_NAME = "VaultOS.ipa"
BUNDLE_ID = "com.shplash.vaultos"
API_HOST = "api.github.com"
USER_AGENT = "VaultOS-update-source (+https://github.com/shplash/vaultos)"

# A release tag must be an Apple-style version: v1, 1.2 or v1.2.3. Anything
# else ("private-builds", "v1.0-rc1", "release-1.0") is not a public release
# and must never reach the source.
TAG_PATTERN = re.compile(r"^v?\d+(\.\d+){0,2}$")
VERSION_PATTERN = re.compile(r"^\d+(\.\d+){0,2}$")

APP = {
    "name": "VaultOS",
    "bundleIdentifier": BUNDLE_ID,
    "developerName": "shplash",
    "subtitle": "Fallout and Fallout 2 on iPhone and iPad",
    "localizedDescription": (
        "Play Fallout and Fallout 2 on iOS. Both games in one app, each with its own "
        "install, saves and touch controls, which you can move, resize, fade and colour.\n\n"
        "Bring your own copy of the games to import."
    ),
    "iconURL": "https://raw.githubusercontent.com/shplash/vaultos/main/assets/appicon.png",
    "minOSVersion": "14.0",
    "website": "https://github.com/shplash/vaultos",
    "tintColor": "#729864",
}


def fail(message):
    print("update-source: " + message, file=sys.stderr)
    sys.exit(1)


def api(path):
    url = "https://" + API_HOST + path
    request = urllib.request.Request(url)
    request.add_header("Accept", "application/vnd.github+json")
    request.add_header("User-Agent", USER_AGENT)
    # The token goes to api.github.com and nowhere else, even if this helper
    # is ever pointed at another host.
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token and urllib.parse.urlparse(url).hostname == API_HOST:
        request.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)


def version_from_tag(tag):
    """Return the bare version for a valid release tag, or fail."""
    if not isinstance(tag, str) or not TAG_PATTERN.match(tag):
        fail(
            "release tag %r is not a version (expected v1, 1.2 or v1.2.3); "
            "refusing to publish it to the source" % (tag,)
        )
    return tag[1:] if tag.startswith("v") else tag


def release_details(tag):
    # safe="" so a slash in the tag is escaped rather than splitting the path.
    try:
        release = api(
            "/repos/" + REPOSITORY + "/releases/tags/" + urllib.parse.quote(tag, safe="")
        )
    except urllib.error.HTTPError as error:
        fail("looking up release " + tag + " failed: HTTP " + str(error.code))
    except urllib.error.URLError as error:
        fail("looking up release " + tag + " failed: " + str(error.reason))
    if not isinstance(release, dict):
        fail("the release " + tag + " returned no usable data")
    if release.get("draft"):
        fail("the release " + tag + " is a draft; publish it before updating the source")
    if release.get("prerelease"):
        fail("the release " + tag + " is a prerelease; only full releases go in the source")

    version = version_from_tag(release.get("tag_name") or tag)

    assets = release.get("assets") or []
    asset = next(
        (
            item
            for item in assets
            if isinstance(item, dict) and item.get("name") == ASSET_NAME
        ),
        None,
    )
    if asset is None:
        fail("the release " + tag + " carries no " + ASSET_NAME + " asset")

    download_url = asset.get("browser_download_url") or ""
    if not download_url:
        fail("the " + ASSET_NAME + " asset on " + tag + " has no download URL")
    try:
        size = int(asset.get("size") or 0)
    except (TypeError, ValueError):
        size = 0

    return {
        "version": version,
        "date": release.get("published_at") or "",
        "notes": (release.get("body") or "").strip(),
        "downloadURL": download_url,
        "size": size,
    }


def _version_tuple(version):
    """(major, minor, patch) for a valid version string, else None.

    A leading "v" is tolerated for entries already in the source; missing
    components count as 0, so 1.0 and 1.0.0 compare equal.
    """
    if not isinstance(version, str):
        return None
    bare = version[1:] if version.startswith("v") else version
    if not VERSION_PATTERN.match(bare):
        return None
    parts = [int(part) for part in bare.split(".")]
    return tuple(parts + [0] * (3 - len(parts)))


def _date_key(value):
    """Parse an ISO-8601 date for sorting; missing/invalid sorts oldest."""
    if not isinstance(value, str) or not value:
        return datetime.min.replace(tzinfo=timezone.utc)
    try:
        parsed = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        return datetime.min.replace(tzinfo=timezone.utc)
    if parsed.tzinfo is None:
        parsed = parsed.replace(tzinfo=timezone.utc)
    return parsed


def _entry_sort_key(entry):
    # Newest version first, then newest date. Entries whose version does not
    # parse (legacy junk) sink to the bottom instead of breaking the sort.
    version = _version_tuple(entry.get("version"))
    return (version if version is not None else (-1, -1, -1), _date_key(entry.get("date")))


def _set_top_level(app, version, date, notes, download_url, size):
    app["downloadURL"] = download_url
    app["version"] = version
    app["versionDate"] = date
    app["size"] = size
    app["versionDescription"] = notes


def apply(data, details):
    if not isinstance(data, dict):
        fail("the source file does not contain a JSON object")
    if not isinstance(details, dict):
        fail("the release details are incomplete")

    version = details.get("version")
    if isinstance(version, str) and version.startswith("v"):
        version = version[1:]
    incoming = _version_tuple(version)
    if incoming is None:
        fail(
            "version %r is not a version (expected 1, 1.2 or 1.2.3); "
            "refusing to publish it to the source" % (details.get("version"),)
        )
    if not details.get("downloadURL"):
        fail("the release details are incomplete")

    apps = data.get("apps")
    if apps is None:
        apps = data["apps"] = []
    if not isinstance(apps, list):
        fail("the source file's \"apps\" is not a list")

    app = next(
        (
            item
            for item in apps
            if isinstance(item, dict) and item.get("bundleIdentifier") == BUNDLE_ID
        ),
        None,
    )
    if app is None:
        app = {}
        apps.append(app)

    # Refresh the app metadata (name, icon, min OS, ...) on every run, while
    # keeping any other fields the source carries (screenshots, versions...).
    app.update(APP)

    versions = app.get("versions")
    if versions is None:
        versions = []
    if not isinstance(versions, list):
        fail("the VaultOS entry's \"versions\" is not a list")
    versions = [item for item in versions if isinstance(item, dict)]

    # The newest version the source already offers, whether the top-level
    # fields or the versions list is the one that knows about it.
    current = _version_tuple(app.get("version"))
    for item in versions:
        known = _version_tuple(item.get("version"))
        if known is not None and (current is None or known > current):
            current = known

    # Insert or refresh this version's entry, preserving extra fields an
    # existing entry may carry; collapse any duplicates of the same version.
    entry = None
    kept = []
    for item in versions:
        if _version_tuple(item.get("version")) == incoming:
            if entry is None:
                entry = item
                kept.append(item)
        else:
            kept.append(item)
    if entry is None:
        entry = {}
        kept.append(entry)
    entry.update(
        {
            "version": version,
            "date": details.get("date") or "",
            "localizedDescription": details.get("notes") or "",
            "downloadURL": details["downloadURL"],
            "size": details.get("size") or 0,
        }
    )
    kept.sort(key=_entry_sort_key, reverse=True)
    app["versions"] = kept

    # Top-level fields (what older AltStore versions read) only move forward:
    # a newer or equal version updates them, an older retry leaves them alone.
    if current is None or incoming >= current:
        _set_top_level(
            app,
            version,
            details.get("date") or "",
            details.get("notes") or "",
            details["downloadURL"],
            details.get("size") or 0,
        )
    elif _version_tuple(app.get("version")) != current:
        # The top-level fields lag behind the newest listed version (left
        # over from before this guard existed): repair them forward from
        # that entry rather than leaving a stale download in place.
        newest = kept[0]
        if newest.get("downloadURL"):
            newest_version = newest.get("version")
            if isinstance(newest_version, str) and newest_version.startswith("v"):
                newest_version = newest_version[1:]
            _set_top_level(
                app,
                newest_version,
                newest.get("date") or "",
                newest.get("localizedDescription") or "",
                newest["downloadURL"],
                newest.get("size") or 0,
            )

    return data


def write_source(path, data):
    """Write apps.json atomically: temp file in the same directory, then rename."""
    directory = os.path.dirname(os.path.abspath(path))
    handle = tempfile.NamedTemporaryFile(
        mode="w",
        encoding="utf-8",
        dir=directory,
        prefix=".apps-",
        suffix=".tmp",
        delete=False,
    )
    tmp_path = handle.name
    try:
        with handle:
            json.dump(data, handle, indent=2, ensure_ascii=False)
            handle.write("\n")
            handle.flush()
            os.fsync(handle.fileno())
        # Keep the replaced file's permissions (the temp file starts 0600).
        try:
            mode = stat.S_IMODE(os.stat(path).st_mode)
        except OSError:
            mode = 0o644
        os.chmod(tmp_path, mode)
        os.replace(tmp_path, path)
    except BaseException:
        try:
            os.unlink(tmp_path)
        except OSError:
            pass
        raise


def main():
    tag = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("RELEASE_TAG", "")
    if not tag:
        fail("pass the release tag")

    path = os.environ.get("SOURCE_FILE", "apps.json")
    try:
        with open(path, "r", encoding="utf-8") as handle:
            data = json.load(handle)
    except OSError as error:
        fail("cannot read " + path + ": " + str(error))
    except ValueError as error:
        fail(path + " is not valid JSON: " + str(error))

    details = release_details(tag)
    data = apply(data, details)
    write_source(path, data)

    print("update-source: VaultOS " + details["version"] + " (" + str(details["size"]) + " bytes) written to " + path)


if __name__ == "__main__":
    main()

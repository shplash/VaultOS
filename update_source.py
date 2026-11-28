#!/usr/bin/env python3

import json
import os
import re
import sys
import urllib.parse
import urllib.request

REPOSITORY = "shplash/vaultos"
ASSET_NAME = "VaultOS.ipa"
BUNDLE_ID = "com.shplash.vaultos"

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
    request = urllib.request.Request("https://api.github.com" + path)
    request.add_header("Accept", "application/vnd.github+json")
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    if token:
        request.add_header("Authorization", "Bearer " + token)
    with urllib.request.urlopen(request, timeout=30) as response:
        return json.load(response)


def release_details(tag):
    release = api("/repos/" + REPOSITORY + "/releases/tags/" + urllib.parse.quote(tag))

    assets = release.get("assets") or []
    asset = next((item for item in assets if item.get("name") == ASSET_NAME), None)
    if asset is None:
        asset = next((item for item in assets if str(item.get("name", "")).lower().endswith(".ipa")), None)
    if asset is None:
        fail("the release " + tag + " carries no IPA")

    tag_name = release.get("tag_name") or tag
    return {
        "version": re.sub("^[vV]", "", tag_name),
        "date": release.get("published_at") or "",
        "notes": (release.get("body") or "").strip(),
        "downloadURL": asset.get("browser_download_url") or "",
        "size": int(asset.get("size") or 0),
    }


def apply(data, details):
    if not details.get("version") or not details.get("downloadURL"):
        fail("the release details are incomplete")

    apps = data.setdefault("apps", [])
    app = next((item for item in apps if item.get("bundleIdentifier") == BUNDLE_ID), None)
    if app is None:
        app = dict(APP)
        app["versions"] = []
        apps.append(app)

    app["downloadURL"] = details["downloadURL"]
    app["version"] = details["version"]
    app["versionDate"] = details["date"]
    app["size"] = details["size"]
    app["versionDescription"] = details["notes"]

    versions = [item for item in app.get("versions") or [] if item.get("version") != details["version"]]
    versions.insert(0, {
        "version": details["version"],
        "date": details["date"],
        "localizedDescription": details["notes"],
        "downloadURL": details["downloadURL"],
        "size": details["size"],
    })
    app["versions"] = versions

    return data


def main():
    tag = sys.argv[1] if len(sys.argv) > 1 else os.environ.get("RELEASE_TAG", "")
    if not tag:
        fail("pass the release tag")

    path = os.environ.get("SOURCE_FILE", "apps.json")
    with open(path, "r", encoding="utf-8") as handle:
        data = json.load(handle)

    details = release_details(tag)
    data = apply(data, details)

    with open(path, "w", encoding="utf-8") as handle:
        json.dump(data, handle, indent=2, ensure_ascii=False)
        handle.write("\n")

    print("update-source: VaultOS " + details["version"] + " (" + str(details["size"]) + " bytes) written to " + path)


if __name__ == "__main__":
    main()

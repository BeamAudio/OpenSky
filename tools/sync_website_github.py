#!/usr/bin/env python3
"""Sync GitHub Releases, contributors, repo stats, and commits into website/_data/."""

from __future__ import annotations

import argparse
import json
import os
import re
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DATA_DIR = ROOT / "website" / "_data"
REPO = "BeamAudio/OpenSky"
API = f"https://api.github.com/repos/{REPO}"


def fetch_json(url: str) -> object:
    headers = {"Accept": "application/vnd.github+json", "User-Agent": "opensky-website-sync"}
    token = os.environ.get("GITHUB_TOKEN", "").strip()
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, headers=headers)
    with urllib.request.urlopen(req, timeout=20) as resp:
        return json.loads(resp.read().decode("utf-8"))


def classify_channel(tag: str, name: str, assets: list[dict]) -> str:
    text = f"{tag} {name} " + " ".join(a["name"] for a in assets)
    low = text.lower()
    if "aircraft" in low or "p2002" in low or "sierra" in low:
        return "aircraft"
    if tag.lower().startswith("terrain") or ("terrain-" in low and "opensky-0." not in low):
        return "terrain"
    return "core"


def summarize_body(body: str) -> str:
    for line in body.splitlines():
        s = re.sub(r"[`*_>#]+", "", line).strip()
        s = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", s)
        if len(s) >= 24 and not s.startswith("http"):
            return s[:200] + ("…" if len(s) > 200 else "")
    return ""


def normalize_release(raw: dict) -> dict:
    tag = raw.get("tag_name") or ""
    name = raw.get("name") or tag
    assets_raw = raw.get("assets") or []
    assets = []
    videos = []
    for a in assets_raw:
        aname = a.get("name", "")
        url = a.get("browser_download_url", "")
        size_mb = round(a.get("size", 0) / (1024 * 1024), 1)
        if aname.lower().endswith(".mp4"):
            videos.append({"name": aname, "url": url, "size_mb": size_mb})
        elif not aname.endswith("SHA256SUMS.txt"):
            assets.append({"name": aname, "url": url, "size_mb": size_mb})
    channel = classify_channel(tag, name, assets_raw)
    return {
        "tag": tag,
        "version": tag.lstrip("v"),
        "name": name,
        "channel": channel,
        "prerelease": bool(raw.get("prerelease", False)),
        "published_at": (raw.get("published_at") or "")[:10],
        "url": raw.get("html_url") or f"https://github.com/{REPO}/releases/tag/{tag}",
        "summary": summarize_body(raw.get("body") or ""),
        "assets": assets,
        "videos": videos,
    }


def sync() -> tuple[dict, dict]:
    repo_raw = fetch_json(API)
    releases_raw = fetch_json(f"{API}/releases?per_page=20")
    commits_raw = fetch_json(f"{API}/commits?sha=main&per_page=10")
    contributors_raw = fetch_json(f"{API}/contributors?per_page=12")

    releases = [normalize_release(r) for r in releases_raw if not r.get("draft")]
    latest_core = next((r for r in releases if r["channel"] == "core" and not r["prerelease"]), None)
    if latest_core is None and releases:
        latest_core = releases[0]

    videos = []
    for r in releases:
        for v in r["videos"]:
            videos.append({
                "title": r["name"],
                "tag": r["tag"],
                "channel": r["channel"],
                "published_at": r["published_at"],
                "name": v["name"],
                "url": v["url"],
            })

    rel_doc = {
        "repo": REPO,
        "latest_core": latest_core,
        "releases": releases,
        "videos": videos,
    }
    act_doc = {
        "repo": REPO,
        "repo_stats": {
            "stars": int(repo_raw.get("stargazers_count", 0)),
            "forks": int(repo_raw.get("forks_count", 0)),
            "pushed_at": (repo_raw.get("pushed_at") or "")[:10],
        },
        "contributors": [
            {
                "login": u.get("login") or "",
                "avatar_url": u.get("avatar_url") or "",
                "url": u.get("html_url") or "",
                "contributions": int(u.get("contributions", 0)),
            }
            for u in contributors_raw
            if u.get("login")
        ],
        "commits": [
            {
                "sha": (c.get("sha") or "")[:7],
                "date": ((c.get("commit") or {}).get("author") or {}).get("date", "")[:10],
                "author": (c.get("author") or {}).get("login")
                          or ((c.get("commit") or {}).get("author") or {}).get("name") or "",
                "message": ((c.get("commit") or {}).get("message") or "").splitlines()[0],
                "url": c.get("html_url") or "",
            }
            for c in commits_raw
        ],
    }

    DATA_DIR.mkdir(parents=True, exist_ok=True)
    (DATA_DIR / "github_releases.json").write_text(json.dumps(rel_doc, indent=2) + "\n", encoding="utf-8")
    (DATA_DIR / "github_activity.json").write_text(json.dumps(act_doc, indent=2) + "\n", encoding="utf-8")
    return rel_doc, act_doc


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--check", action="store_true", help="Verify generated JSON schema and non-empty data")
    args = ap.parse_args()

    rel_doc, act_doc = sync()
    if args.check:
        assert rel_doc.get("latest_core"), "missing latest_core"
        assert len(rel_doc.get("releases", [])) > 0, "no releases synced"
        assert len(act_doc.get("commits", [])) > 0, "no commits synced"
        assert len(act_doc.get("contributors", [])) > 0, "no contributors synced"
    print(
        f"[WEB-SYNC] Synced {len(rel_doc['releases'])} releases, {len(rel_doc['videos'])} videos, "
        f"{len(act_doc['commits'])} commits, {len(act_doc['contributors'])} contributors"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

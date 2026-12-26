# CLI NEWS

A tiny RSS/Atom news reader for the terminal, written in plain ANSI C (C89) for Linux and BSD systems.

It lists headlines with their website and full link, lets you move through them with the keyboard, filter cached news by RSS source, manage your feed list (add and delete sources) without leaving the program, and opens the selected story in the browser of your choice, either a terminal browser such as `w3m` or `lynx`, or a graphical one such as Firefox or Chromium.

It is built for small systems: low memory use, low CPU use, and no build dependencies beyond a C compiler.

## Features

* Headline list showing **title**, **site** and the **full link address** (long headlines and links wrap over several lines instead of being cut off)
* Keyboard-only navigation, including `Home` and `End` to jump to the newest and oldest entries
* **Source filtering (`F`)** to view only cached news from a specific RSS/Atom feed, or switch back to `ALL`
* **Feed management inside the source selector**: add a feed with `A` (it appears in the list right away and is downloaded immediately) and delete one with `D`, with an optional `Y`/`N` confirmation controlled by the `ask_del_feed` setting
* **Search** with every match highlighted in the headline, site and link, and a keyboard shortcut to jump from match to match (case-insensitive, also for accented letters such as `ação` and `AÇÃO`)
* Built-in cache pruning (`C`) to delete the oldest news items from both memory and `~/.clinews_cache`
* Feeds are downloaded with `curl`, `fetch`, `wget` or `ftp`, whichever is installed, with a deadline so a stalled server can never freeze the program
* RSS 2.0 and Atom support with a forgiving hand-written parser that stays fast even on broken feeds
* All news is saved to a plain text cache with source tracking (while staying backward-compatible with older cache entries), and your feed list is a plain text file you can edit by hand, comments included
* Bounded memory use: line length, download size and buffer growth are all capped, so a corrupt file or a hostile feed cannot exhaust the memory
* No external libraries: only a C compiler and libc are needed to build it (no curses, no libcurl, no XML library)

## Requirements

* A C compiler (`cc`, `gcc` or `clang`) and `make`
* One of `curl`, `fetch`, `wget` or `ftp` at runtime, for downloading feeds
* A browser of your choice for opening links (optional but recommended)

## Build and install

```
make
./clinews
```

To install system-wide (default prefix is `/usr/local`):

```
make install
```

To remove it, run `make uninstall`. To clean the build, run `make clean`.

## Usage

On first run there are no feeds, so press **A**, type or paste an RSS/Atom URL (for example `https://hnrss.org/frontpage`) and press Enter. The feed is saved and downloaded immediately.

CLI NEWS does not download anything at startup: it shows the cached news right away. Press **R** whenever you want to refresh all feeds.

| Key | Action |
| --- | --- |
| `N` or `Ctrl+N` | Scroll the list down |
| `P` or `Ctrl+P` | Scroll the list up |
| `Home` | Scroll up to the newest entry on the list (not while searching) |
| `End` | Scroll down to the oldest (last) entry on the list (not while searching) |
| `Up` / `Down` | Move the selection |
| `Enter` | Open the selected link in the browser |
| `F` | Filter news by RSS source, and add or delete sources (see below) |
| `A` | Add a new feed (`Esc` cancels) |
| `S` | Search (see below) |
| `C` | Clear oldest news items from the cache (`Esc` cancels) |
| `R` | Refresh all feeds |
| `Q` | Quit |

### Filtering by source

Press **F** to open the RSS source selector. Choose `ALL (no filter)` to see every cached item, or pick a specific feed to narrow the list to that source. Each source is listed as its website followed by its feed URL, and the cursor starts on the source that is currently active. When a filter is active, the top bar displays `Filter: <feed-url>`.

| Key | Action in filter menu |
| --- | --- |
| `Up` / `P` | Move up |
| `Down` / `N` | Move down |
| `Home` / `End` | Jump to the first (`ALL`) or last source |
| `Enter` | Apply the selected filter |
| `A` | Add a new feed (see below) |
| `D` | Delete the selected feed (see below) |
| `Esc` or `Q` | Cancel and keep the current filter |

The bottom bar of the selector also shows the result of your actions, for example `That feed is already configured.`, `Invalid URL: ...` or `Deleted feed: ...`.

Matching ignores scheme differences (`http` vs `https`), leading `www.`, and trailing slashes. Older cache entries saved without a feed URL, and entries whose feed URL you have since changed in `~/.clinews_feeds`, are matched by website instead (a sub-domain such as `feeds.example.com` counts as the same site as `example.com`), so older news are still found when filtering. Entries that a refresh finds again learn which feed serves them, and the cache is rewritten once at the end of that refresh to keep the information. If two of your feeds are on the same website, an old entry with no recorded feed shows under both of them rather than being lost.

### Adding a feed

Press **A** from the news list, or from the source selector. Type or paste the feed URL and press Enter (`Esc` cancels).

* Only `http://` and `https://` URLs without spaces are accepted.
* A feed that is already configured is rejected, even if it is spelled differently (`http` vs `https`, `www.`, upper-case letters, trailing slash).
* The URL is appended to `~/.clinews_feeds` and downloaded immediately. If the download fails the feed is still kept, so you can try again with `R`.
* When you add a feed from the source selector, the new feed appears in the list and is highlighted right away.

### Deleting a feed

Open the source selector with **F**, move to the feed you want to remove and press **D**.

* If `ask_del_feed` is `y` (the default), the bottom bar asks `Delete feed "<url>"? (Y/N):`. Press `Y` to delete, or `N` or `Esc` to keep the feed. With `ask_del_feed=n` the feed is deleted immediately.
* `ALL (no filter)` is not a feed and cannot be deleted.
* The feed is removed from the list and its line is removed from `~/.clinews_feeds`. Every other line of that file (comments, notes, disabled entries) is left exactly as you wrote it.
* The news already cached from that feed are **not** deleted. They stay in the `ALL` view (use `C` to prune old news) and, being matched by website, may also remain visible under another feed from the same site.
* If you delete the feed you are currently filtering by, the filter is reset to `ALL`.

### Search

Press **S**, type a word or phrase and press Enter. Every match is highlighted in yellow, and the current match is shown in red and underlined. The top bar shows the search text and the position, for example `Search "brasil" 3/17`. While a filter is active, the search covers only the filtered list.

| Key | Action in search mode |
| --- | --- |
| `Down` or `Right` | Go to the next match (wraps to the first) |
| `Up` or `Left` | Go to the previous match (wraps to the last) |
| `Enter` | Open the link of the current item |
| `N` / `P` | Still scroll the list |
| `Esc` or `Q` | End the search and remove the highlights |

`Home` and `End` are disabled while a search is active. Press **S** again at any time to start a new search. If nothing matches, the previous search (if any) stays active.

### Clearing the cache

Press **C**, enter the number of oldest entries you want to delete, and press Enter. Only positive whole numbers up to the current number of items in the cache are accepted (negative numbers, zero, and non-digit characters are rejected). The selected number of oldest entries is removed from the list and `~/.clinews_cache` is rewritten safely via a temporary file.

## Files

All files live in your home directory:

| File | Purpose |
| --- | --- |
| `~/.clinews_feeds` | Your feed URLs, one per line (`#` starts a comment) |
| `~/.clinews_cache` | Saved news, one `title<TAB>link<TAB>feed` per line, never duplicated |
| `~/.clinews_config` | Settings (created automatically on first run) |

Older two-column (`title<TAB>link`) cache entries are still supported and are automatically updated with their source feed URL during refresh. The cache only grows unless you clear entries with `C` or edit the file by hand.

You can edit `~/.clinews_feeds` by hand while the program is not running. Blank lines and `#` comments are fine, and they are preserved when the program deletes a feed. Lines that are not valid feed URLs are ignored: a feed URL must start with `http://` or `https://`, contain no spaces or tabs, and be shorter than 2048 characters.

Lines longer than about 4.6 KB in the cache or feeds file are treated as corrupt and skipped, instead of being loaded into memory. Normal headlines (up to 511 characters) and links (up to 2047 characters) are never affected.

## Configuration

Edit `~/.clinews_config`. Lines starting with `#` are ignored.

```
# Program used to open links (arguments allowed, no quoting)
browser=w3m

# Force terminal handling on or off: yes / no (default: auto-detect)
#browser_terminal=no

# Ask Y/N confirmation before deleting a feed source: y / n
ask_del_feed=y

# Command used to download a feed; the URL is appended
#fetch=curl -fsSL --max-time 30
```

* **browser**: if not set, CLI NEWS uses the first one it finds of `w3m`, `lynx`, `links`, `elinks`, `xdg-open`, `firefox`, `chromium`. Terminal browsers take over the screen and return to CLI NEWS when you quit them. Graphical browsers are started in the background.
* **browser_terminal**: `yes` or `no` to force terminal-browser handling on or off instead of auto-detecting it from the program name.
* **ask_del_feed**: `y` (default) asks for a `Y`/`N` confirmation before a feed is deleted with `D`; `n` deletes immediately without asking. `y`, `yes`, `true` and `1` mean yes; `n`, `no`, `false` and `0` mean no. If the setting is missing from an existing config file it is added automatically with the default `y`; a commented-out `#ask_del_feed=` line is respected and not duplicated.
* **fetch**: if not set, CLI NEWS uses the first of `curl`, `fetch`, `wget` or `ftp` found in your `PATH`.

Config lines longer than 511 characters are ignored as a whole.

## Notes

* **Text consoles (tty):** it works on the Linux and BSD text consoles, but there is no graphical session, so set `browser=` to a terminal browser such as `w3m` or `lynx`.
* **Refreshing:** feeds are downloaded one at a time, so the program does not react to the keyboard until the refresh finishes (except `Ctrl+C`, which quits immediately). A whole download is limited to 60 seconds, after which the downloader is stopped and the feed counts as failed, and a feed larger than 8 MB is rejected. The deadline can be changed when compiling, for example with `-DFETCH_DEADLINE=30`.
* **Memory and CPU:** the whole cache is kept in memory. Each cached item stores a short hash of its link, so a refresh recognises news it already has without comparing every link with the whole cache, and the match counter of a search is calculated once and then simply moves with the arrow keys. Use `C` now and then if memory is very limited.
* **Encodings:** feeds are expected to be UTF-8. Other encodings show unconvertible characters as `?`.
* **Safety:** only `http://` and `https://` links are accepted, control characters in feeds are stripped, and downloaders and browsers are started without a shell, so a feed cannot run commands on your machine. A malformed feed with thousands of unclosed tags is parsed in linear time.

## License

Copyright (C) 2026 Tálison de C. (<https://github.com/talisondec>)

This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation; either version 2 of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

See the `LICENSE` file for the full license text.

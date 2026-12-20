# CLI NEWS

A tiny RSS/Atom news reader for the terminal, written in plain ANSI C (C89) for Linux and BSD systems.

It lists headlines with their website and full link, lets you move through them with the keyboard, filter cached news by RSS source, and opens the selected story in the browser of your choice, either a terminal browser such as `w3m` or `lynx`, or a graphical one such as Firefox or Chromium.

## Features

* Headline list showing **title**, **site** and the **full link address** (long headlines and links wrap over several lines instead of being cut off)
* Keyboard-only navigation, including `Home` and `End` to jump to the newest and oldest entries
* **Source filtering (`F`)** to view only cached news from a specific RSS/Atom feed, or switch back to `ALL`
* **Search** with every match highlighted in the headline, site and link, and a keyboard shortcut to jump from match to match (case-insensitive, also for accented letters such as `ação` and `AÇÃO`)
* Built-in cache pruning (`C`) to delete the oldest news items from both memory and `~/.clinews_cache`
* Feeds are downloaded with `curl`, `fetch`, `wget` or `ftp`, whichever is installed
* RSS 2.0 and Atom support with a forgiving hand-written parser
* All news is saved to a plain text cache with source tracking (while staying backward-compatible with older cache entries), and your feed list is a plain text file you can edit by hand
* Arbitrary-length line reading for both `~/.clinews_feeds` and `~/.clinews_cache`, so long headlines or URLs are never dropped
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

| Key | Action |
| --- | --- |
| `N` or `Ctrl+N` | Scroll the list down |
| `P` or `Ctrl+P` | Scroll the list up |
| `Home` | Scroll up to the newest entry on the list |
| `End` | Scroll down to the oldest (last) entry on the list |
| `Up` / `Down` | Move the selection |
| `Enter` | Open the selected link in the browser |
| `F` | Filter news by RSS source (see below) |
| `A` | Add a new feed (`Esc` cancels) |
| `S` | Search (see below) |
| `C` | Clear oldest news items from the cache (`Esc` cancels) |
| `R` | Refresh all feeds |
| `Q` | Quit |

### Filtering by source

Press **F** to open the RSS source selector. Choose `ALL (no filter)` to see every cached item, or pick a specific feed to narrow the list to that source. When a filter is active, the top bar displays `Filter: <feed-url>`.

| Key | Action in filter menu |
| --- | --- |
| `Up` / `P` | Move up |
| `Down` / `N` | Move down |
| `Home` / `End` | Jump to the first (`ALL`) or last source |
| `Enter` | Apply the selected filter |
| `Esc` or `Q` | Cancel and keep the current filter |

Matching ignores scheme differences (`http` vs `https`), leading `www.`, and trailing slashes. Older cache entries saved without a feed URL are matched by website host and automatically tagged with their feed URL the next time that feed is refreshed.

### Search

Press **S**, type a word or phrase and press Enter. Every match is highlighted in yellow, and the current match is shown in red and underlined. The top bar shows the search text and the position, for example `Search "brasil" 3/17`.

| Key | Action in search mode |
| --- | --- |
| `Down` or `Right` | Go to the next match (wraps to the first) |
| `Up` or `Left` | Go to the previous match (wraps to the last) |
| `Enter` | Open the link of the current item |
| `N` / `P` | Still scroll the list |
| `Esc` or `Q` | End the search and remove the highlights |

Press **S** again at any time to start a new search. If nothing matches, the previous search (if any) stays active.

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

## Configuration

Edit `~/.clinews_config`. Lines starting with `#` are ignored.

```
# Program used to open links (arguments allowed, no quoting)
browser=w3m

# Force terminal handling on or off: yes / no (default: auto-detect)
#browser_terminal=no

# Command used to download a feed; the URL is appended
#fetch=curl -fsSL --max-time 30
```

* **browser**: if not set, CLI NEWS uses the first one it finds of `w3m`, `lynx`, `links`, `elinks`, `xdg-open`, `firefox`, `chromium`. Terminal browsers take over the screen and return to CLI NEWS when you quit them. Graphical browsers are started in the background.
* **fetch**: if not set, CLI NEWS uses the first of `curl`, `fetch`, `wget` or `ftp` found in your `PATH`.

## Notes

* **Text consoles (tty):** it works on the Linux and BSD text consoles, but there is no graphical session, so set `browser=` to a terminal browser such as `w3m` or `lynx`.
* **Refreshing:** feeds are downloaded one at a time, and each download can take up to 30 seconds. `Ctrl+C` quits immediately.
* **Encodings:** feeds are expected to be UTF-8. Other encodings show unconvertible characters as `?`.
* **Safety:** only `http://` and `https://` links are accepted, control characters in feeds are stripped, and downloaders and browsers are started without a shell, so a feed cannot run commands on your machine.

## License

Copyright (C) 2026 Tálison de C. (<https://github.com/talisondec>)

This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation; either version 2 of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

See the `LICENSE` file for the full license text.
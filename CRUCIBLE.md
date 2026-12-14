<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 David Behnke -->

# Crucible maintainer notes

Crucible is a downstream build of [RadioFoundry](https://github.com/radiofoundry/radiofoundry) for seven radios, two of them experimental.
[README.md](README.md) is the public face; this page is for whoever builds, releases and merges it, people and coding
agents alike. Everything in [AGENTS.md](AGENTS.md) still applies. This page adds what is different downstream.

## Rules

1. **Our own project, upstream's changes welcome.** Crucible is GPL-3.0-or-later and sends nothing back to
   RadioFoundry. We still merge `upstream/main` (MIT code may go into a GPL work) and take the best of other firmware
   under GPL-3.0-compatible licenses, with credit ([CREDITS.md](CREDITS.md), [AGENTS.md](AGENTS.md) rule 1). Keep
   the diff in RadioFoundry's own files small, so the merges stay cheap.
2. **Merge, never rebase.** `main` merges `upstream/main`. Shared history is what keeps those merges cheap. Never
   rewrite `main`.
3. **Thin identity layer.** What users see says Crucible. Internal names stay RadioFoundry's (`rfoundry_*` files,
   `CONFIG_*` switches, `RFOUNDRY_*` macros, the debug link and host link protocols, USB vendor and product ids), so
   upstream changes keep applying. Identity comes from [crucible.toml](crucible.toml) and a few build settings, not
   from edits scattered through shared code.
4. **Seven radios, two experimental.** `crucible.toml [radios]` lists the radios we ship. Releases, CI, the generated
   docs and the flasher read that list.

   | Radio | Board | Mark |
   |---|---|---|
   | AnyTone AT-D578UV | `d578uv` (GD32), `d578uva` (AT32) | Experimental: one radio, two boards by MCU; the GD32 build is in testing, the AT32 build in early testing; no hotspot image yet (u198) |
   | Radioddity DB25-D PRO | `db25d` | |
   | Baofeng DM-1701 | `dm1701` | |
   | Baofeng DM-32UV | `dm32` | |
   | Baofeng DM-36 | `dm36` | Experimental: still needs work in RadioFoundry; a noticeable hiss on the speaker |
   | TYT MD-9600 | `md9600` | |
   | TYT MD-UV380 | `mduv380` | |

   `crucible.toml [[experimental]]` marks a radio of `[radios]` Experimental, with a note of what is known to be
   wrong. It gets every release as the others; the mark and the note show wherever a user picks or reads about a
   radio: the front page's radio list, the flasher's radio picker and a notice on every step after it (the write's
   too), the Codeplug Editor's toolbar, the usage guide and the release notes. The flasher and the editor show the note
   from site/i18n's `flash.experimental.note.<id>`, whose English must match crucible.toml (the site build checks).
   Two radios that share a cable and boot ROM stub (the DM-32UV and the DM-36) are kept apart by the flasher's loader
   check: when the connected radio is not the one picked, it stops before anything is written and names the radio to
   pick.
   Three more tables are in the tools for later use, none in use now: `[[paused]]`, a radio left out of `[radios]`
   whose development is paused (the flasher offers its releases up to `last`); `[[hidden]]`, a radio built and
   packaged but never listed, installed when the radio connected for its `under` radio turns out to be it
   (`hidden.js`); `[[editor.radios]]`, a codeplug-only radio of the Codeplug Editor. `[[variants]]` is in use: a
   second image of a radio in `[radios]`, built with `make VARIANT=<id>` from `config/crucible-variants/<id>.mk` (the
   hotspot image of every radio, [ADR 013](docs/crucible/adr/013-md9600-repeater-image.md) revision 2). Other boards' files stay
   untouched: deleting them would turn every upstream change to them into a conflict. These lists are the one
   exception to AGENTS.md's "no list of radios" rule.
5. **Keep the notices, give credit.** `LICENSE` (GPL-3.0), `LICENSE-MIT` (RadioFoundry's), `AUTHORS`,
   `CONTRIBUTORS`, [CREDITS.md](CREDITS.md) and every SPDX and copyright line stay. A file we change
   gets `Copyright (c) 2026 David Behnke` below the existing lines, never in place of them ([FORKING.md](FORKING.md)).
6. **Not RadioFoundry.** Nothing we publish may look like it comes from, or is supported by, the RadioFoundry project.
   Support questions come to us. Crucible sends nothing to RadioFoundry's services (build API, flash log, error
   reports).

## Branches and remotes

| Name | What |
|---|---|
| `main` | What we release. Every release is tagged on it. |
| feature branches | Work in progress; upstream candidates are branched from `upstream/main`, not from `main`. |
| `origin` | `https://github.com/wc8mi/crucible` |
| `upstream` | `https://github.com/radiofoundry/radiofoundry` |

## Merging RadioFoundry

The Upstream sync workflow does this every Monday and opens a pull request, or an issue when it can't. By hand:

```
tools/crucible_sync.sh        # fetches upstream, merges into sync/upstream-<date>-<hash>; pushes nothing
JOBS=8 python3 tools/crucible_ci.py   # ends with "all runs passed"
```

The script keeps files Crucible deleted deleted (RadioFoundry's workflows, the feature and radio request forms) when
upstream changes them. Any other conflict is for a person: resolve it in favor of upstream's behavior unless the
carried change is the point. Our files that upstream also has (README.md, the issue and PR templates) keep our side.
Merge the sync branch into `main` through a pull request.

After the merge, check:

- `python3 tools/boards.py docs` changes nothing, or commit what it writes.
- A new feature switch upstream added: on or off in [config/crucible.mk](config/crucible.mk), and in crucible.toml
  `[ci] matrix` if a release might turn it off.
- A UI change: regenerate the gallery (`make -C tests/host ui-gallery`), and look at the boot and About screens.

## Features and defaults

Nothing is removed from the tree. A feature Crucible doesn't ship is off by default in
[config/crucible.mk](config/crucible.mk), read after each board's own `config.mk`; the board files stay upstream's.

| Feature | In Crucible |
|---|---|
| FM, DMR, P25, NXDN | On |
| YSF | On: DN, VW and V/D mode 1. Still incomplete (no Group Monitor, no data), but from 0.3.0 releases are full releases, not pre-releases (KF8S, 2026-11-29) |
| Voice prompts | On (`config/crucible.mk`) on each radio with a voice area, from 0.11.0 (u80, [voice-prompts.md](docs/spec/voice-prompts.md)). The radio speaks once a pack is loaded (the site's Voice prompts page). About 8.4 KB of flash |
| D-STAR | Off. The owner deferred it on 2026-12-04 ([ADR 012](docs/crucible/adr/012-dstar.md)). |
| M17 | On (`config/crucible.mk`) since a clean two-way call between two radios ([ADR 006](docs/crucible/adr/006-m17.md) 9). Voice calls both ways |
| DMR Emergency | Off in the release images and the maximal build (`config/crucible.mk`) |
| Trunking (DMR Tier III, P25 trunked) | Off (`config/crucible.mk`), and out of the maximal build |
| MMDVM hotspot, split duplex, single frequency repeater | Per radio, where the flash allows (`config/crucible.mk`, u121, KF8S 2026-12-04): the DM-32UV and DM-36 have all three, the DB25-D the hotspot and the single frequency repeater (its board leaves split duplex off). The STM32F4 radios leave their flash to YSF VW and M17; the MD-9600 is to get a repeater image of its own. Set by platform in `config/crucible.mk` (the HR_C7000 radios), not by radio. The maximal build keeps each radio's choice and leaves out Chinese, the CJK glyphs and French on the HR_C7000 radios, so it still fits with D-STAR transmit to come; the STM32F4 radios' maximal builds still build French. No Crucible radio ships Chinese, so CI no longer builds it |
| Zone sharing | Off (`config/crucible.mk`), and out of the maximal build: 18 KB of flash |
| Web control page (`CONFIG_NET_WEBCTL`) and programs on `/ws` | On the MD-9600 only (`config/crucible.mk`). `CONFIG_NET_HTTP` stays on: the flasher uses its `/api/usb` to get a radio out of network mode |
| Audio after an update | The first start after each firmware change sets Mic AGC, Digital AGC RX and Digital AGC TX On (`CONFIG_AUDIO_AGC_ON_UPDATE`, [ADR 003](docs/crucible/adr/003-digital-agc.md) revision 1). Users can turn them Off until the next release |
| Languages | English only: Spanish is off on every radio (`config/crucible.mk`), for its flash. The catalogs and their checks stay, and the maximal builds that have room still build it. The fonts keep the accented letters for names (`CONFIG_FONT_LATIN1`), except on a radio whose `config.mk` leaves Spanish out |
| Scan delay | 5 s by default (RadioFoundry's is 2 s): the value of `RADIO_SCAN_DELAY_MS` in `core/radio/radio.h`; keep 5000u on a merge conflict |
| IP services, satellite tracking | On, best effort: upstream maintains them; their host tests run, but a failure alone doesn't block a release |

## CI

[Crucible CI](.github/workflows/crucible-ci.yml) runs on every pull request to `main` and every push to it.
RadioFoundry's workflows are deleted here: their nightly and hardware jobs need runners Crucible doesn't have.

| Part | What |
|---|---|
| Boards | Only crucible.toml `[radios]` (and `[[hidden]]`, none now): `tools/ci.sh` narrows any selection to them. A paused radio (`[[paused]]`) is not built |
| Builds | Each board's default and maximal configuration, each of its crucible.toml `[[variants]]` (with the stack check and its board registry check), plus each switch in crucible.toml `[ci] matrix` built off |
| Host tests | All of them, including the audio tests (RX AGC, mic gain, beeps, the synthesized voice set) |
| Codeplug | The regression check (`tools/ci.sh` step `codeplug`, [cps-and-codeplug.md](docs/dev/cps-and-codeplug.md#regression-check)): golden codeplugs of every mode against the radio's codeplug code with each kind switch in `[ci] matrix` or `config/crucible.mk` off, and on each radio in `[radios]` |
| Checks | Python, docs, translations, licenses, the web flasher tests, the generated mark (`tools/crucible_mark.py --check`) |

Locally, `JOBS=8 python3 tools/crucible_ci.py` (Arm toolchain on `PATH`, Docker for C-SKY) runs it all on the build
host as three runs side by side, each in its own build tree: the checks (every `tools/ci.sh` step but firmware, under
uv, `build/ci`), the Arm boards' firmware (`build/ci-arm`) and the C-SKY boards' firmware in
`tools/docker/csky-toolchain/run.sh` (`build/ci-csky`). It fails unless all pass and each board selected has an `ok`
line (a bare ci.sh without `csky-elf-gcc` skips those boards and still prints "all checks passed"). Its options are
ci.sh's (`--quick`, `--board a,b`, `--steps`); `--dry-run` prints the commands. Logs are in `build/crucible-ci/`.
The runs share one tree, so no run writes a file another reads: `make registry` brings the board registry
(`tools/rfoundry/rfoundry/registry.json`) up to date once before they start (it stops if that left it stale), and the check that a variant's make
regenerates it unchanged writes its copy to the run's own build tree. Listening tests on the radios go in the bring-up records
(`tools/bringup.py`); recordings are never committed.

**When to run what.** CI runs once per release, and a fix is checked where it is made (Dave, 2026-12-04):

| When | Run |
|---|---|
| A pull request into a release branch or `main` that changes firmware | `crucible_ci.py --board <each board it touches> --steps host,python,firmware`: the full matrix of those boards, so the release gate confirms instead of discovering. A change to shared code (`core/`, `drivers/`, `platform/`) touches every board |
| A docs, site or tools change | `crucible_ci.py --steps python` (and `--steps host` for a test change) |
| The release gate | `crucible_ci.py` once on the release branch's tip |
| A failure at the gate, fixed by a narrow change | Only what the fix touches: the board's `--steps firmware`, plus `host` when tests or shared code changed. Not the whole gate again |
| `main` after the release branch merges | Nothing, when its tree is the tested tip's ([Merging RadioFoundry](#merging-radiofoundry) still runs the full gate after an upstream merge) |

## Build and package

Commit reviewed changes on `main` first. Initialize the submodules and install both toolchains as described in
[building](docs/dev/building.md). Then run:

```
python3 tools/kf8s_build.py --self-test
python3 tools/kf8s_build.py --jobs 8
```

The wrapper refuses other branches and dirty trees. A release never waits on upstream: whether to merge RadioFoundry
first is the maintainer's call. The wrapper fetches RadioFoundry's main (the remote whose URL is crucible.toml
`upstream`, else `origin`); offline, it warns and uses the ref fetched last. The build's upstream is the newest
RadioFoundry commit it contains (the merge base with that main). When RadioFoundry's main has commits the build lacks,
the wrapper prints how many, the newest one and its date, and how to merge (`tools/crucible_sync.sh`), then goes on
building. `build.json` records `upstream`, `upstream_main` and `upstream_behind`, and `crucible_release.py notes` says
how many newer commits were left out. `--upstream <commit>` pins a different RadioFoundry commit; it must be on
RadioFoundry's main and in the build. It builds each
radio in crucible.toml `[radios]` (and `[[hidden]]`) with every band/power option (`--board` narrows that), then each
`[[variants]]` image of that radio (`VARIANT=<id>`, `"variant"` in `build.json`, `rfoundry-<board>-<id>-<version>.bin`), runs each image's stack
check, rejects build warnings, and packages codec-free images with flasher manifests and license notices.
`--voice-pack <file.cvp>` (repeat it for more languages) adds a voice pack under `voice/` in the ZIP, in `SHA256SUMS`,
in `build.json` `voice` and in the README. Each pack is checked as the radio checks it before anything is built; two
packs with the same language and name are refused. A release with no pack is as before: the radio stays silent.

Every image, manifest and ZIP in one batch is named by its version (see [Versions](#versions)), for example
`v0.1.0`. The ZIP is `crucible-<version>.zip`; its README says the build
is Crucible's and sends help to Crucible's issues. The version is the release field the radio shows (splash, About,
the debug link's `release=`); the Git commit, build-source metadata and crash ID keep their normal meaning, and
`build.json` records the upstream and Crucible commits. The old `kf8sfork` and `kf8sforkysf` branches still build every
board under their dated `kf8s-` and `kf8sysf-` labels.

Output is under `build/kf8s/<version>/`. The ZIP includes every image and manifest, `SHA256SUMS`, build metadata,
`LICENSE`, `LICENSE-MIT`, `CREDITS.md`, `AUTHORS`, `CONTRIBUTORS` and third-party licenses. Keep those notices when sharing it, as
[FORKING.md](FORKING.md) requires. No AMBE codec is included.

Host tests and firmware checks do not replace listening tests on the radios. No build command flashes or keys a radio.

## Versions

Crucible's versions follow [semantic versioning](https://semver.org), starting at 0.1.0. A version is plain
`vMAJOR.MINOR.PATCH`: no `-beta` or other suffix. crucible.toml `[release]` holds the next one; it changes only by a
commit.

| Key | What |
|---|---|
| `version` | The next release. `tools/kf8s_build.py` names the build `v<version>` and refuses a version already tagged here or on origin. |
| `prerelease` | `false` (from 0.3.0) publishes the GitHub release as the latest release: the flasher selects it by default and lists any pre-release only under "Show test releases" (shown only when one exists). `true` marks it a pre-release, a test release, which the flasher lists only under "Show test releases", or when a radio has no full release. |

- After each release, raise the patch in its own commit (0.1.0 to 0.1.1): the resting value assumes fixes only.
- The pull request that merges the first new feature since the last release raises the minor in the same commit
  (0.1.1 to 0.2.0), so `version` always matches what is queued. An upstream merge that adds features counts. 1.0.0 and
  later majors are for changes that break settings or codeplugs; before 1.0.0 a minor may also change them, so say so
  in the notes.
- 0.2.0 was never released. It was queued after v0.1.0 (the YSF VW pull request, #37), and KF8S chose 0.3.0 for the
  next release, the first full release (2026-11-29). There is no v0.2.0 tag or release.
- A failed build reuses its version: remove `build/kf8s/<version>/` and build again. Once a version is tagged it is
  never rebuilt.
- One version, one tag and one ZIP hold both images of each radio: the normal image and the hotspot image
  (`rfoundry-<board>-hotspot-<version>.bin`, ADR 013 revision 2, option A). The hotspot line has no tag of its own.
- Tags are `v` and the version, nothing else: no build metadata (`+...`), because the radio shows the name.
  Upstream's calendar tags (`v26.11`) never look like ours, and `tools/crucible.py tag` checks one.
- Older names stay as tags only, so a report from one of those builds still finds its source: the dated test releases
  (`crucible-<hash>-<hash>-<yymmdd>-<n>`) and `v0.1.0-beta.1`, rebuilt as `v0.1.0`. `v0.1.0`, a pre-release, follows
  them when 0.3.0 is published: its GitHub release is deleted and its tag kept, so the flasher offers no test release
  (KF8S, 2026-11-29, for this release only).


## Publishing a release

Finish building and verifying the package first, with `main` pushed. Then:

```
python3 tools/crucible_release.py notes build/kf8s/<version> > notes.md   # a draft: radios, commits, changes, limits
python3 tools/crucible_release.py publish build/kf8s/<version> --notes notes.md --dry-run
python3 tools/crucible_release.py publish build/kf8s/<version> --notes notes.md
```

Read and edit the draft first: the flasher shows the notes next to the version. `publish` refuses a package whose
ZIP doesn't match its sidecar, whose commit is not on `origin/main`, or whose release already exists. It makes the
annotated tag on the commit in `build.json`, pushes the tag, and creates the release in
[wc8mi/crucible releases](https://github.com/wc8mi/crucible/releases) with the ZIP and its `.zip.sha256` attached: a
pre-release while `[release] prerelease` was true for the build, else the latest release. Keep all license notices
and the link to the [usage guide](docs/kf8sfork/README.md) in the notes. Then raise `[release] version`. The
[Crucible flasher](https://tinker.wc8mi.net/crucible/) lists a release once its site is rebuilt.

Then rebuild the site, which rebuilds and audits the [documentation](#documentation) against the new release (the
version, the switch changes since the release before, each radio's features), and deploy it. Read the
**Releases and versions** page of the result before you copy it. A page the audit rejects stops the build: correct the
page, not the audit.

## Desktop tools

A desktop tool (now the [Debug Recorder](tools/debug-recorder/README.md)) is released apart from the firmware: its own
version, its own tag `<id>-v<version>` (`debug-recorder-v0.1.0`), never a `v<version>` firmware tag, and its own GitHub
release made with `--latest=false`, so the newest firmware release stays the latest. Its asset names start with the
tag, so the site's firmware reader (`crucible-*.zip` with a `.sha256` sidecar) never takes one for firmware, and
`kf8s_build.py` and `crucible_release.py` ignore the tag (`crucible.parse_tag`). The tag goes on the commit the
downloads were built from, which must be on `main`.

1. Build and check the downloads ([packaging](tools/debug-recorder/packaging/README.md): `release.sh`, `verify.sh`).
2. Pin each file's size and SHA-256 in `site/crucible/tools/tools.toml`, in a commit after the one the downloads
   were built from (the downloads name their commit). Merge both to `main`.
3. `gh -R wc8mi/crucible release create <tag> --target <built commit> --latest=false ...` with the five files.
4. Rebuild and deploy the site: its build checks the release's assets against `tools.toml` before the Tools page
   links them.

## Flasher page

The [Crucible flasher](https://tinker.wc8mi.net/crucible/) is one static folder: RadioFoundry's flasher page with
Crucible's shell and look, offering only the releases above. It installs Crucible on a radio with the manufacturer's
firmware and updates a radio with RadioFoundry or Crucible (KF8S, 2026-11-28; [ADR 001](docs/crucible/adr/001-installer-two-paths.md),
revision 2). Each radio in crucible.toml `[radios]` gets an install card from its own words in
`site/crucible/radios/<id>/` (`install.toml`, `update-mode.toml`); the build fails for a radio without them. The front
page also names [RadioFoundry's flash page](https://radiofoundry.org/flash/index.html) for a first install
as a plain link; the site never calls a RadioFoundry service. Build it after publishing a release:

```
uv run --no-project --with-requirements site/requirements.txt python3 tools/crucible_site.py
```

The result is `build/crucible-site/`. Copy it to `/crucible/` on the tinker host. The tool:

- builds the shared site and keeps only the flash page and the files it loads
- downloads each `crucible-*.zip` release (with `gh`, so a private repository works), checks it against its `.zip.sha256`
  and `SHA256SUMS`, and writes the images for the radios in `[radios]`, `[[paused]]` and `[[hidden]]` with `releases/index.json`
  (`--package ZIP` adds a local one, `--no-github` skips the download). Each radio is offered the releases whose ZIP
  holds its image; a paused radio only those up to its `last`, so a newer release never reads as its update
- sets `data-reporting="off"`: the page sends nothing to RadioFoundry's services, and a problem report is saved as a
  file for a wc8mi/crucible issue
- says Crucible wherever the flasher's English says RadioFoundry, and credits RadioFoundry in the footer (not in an
  experimental radio's note, which names the project it waits on)
- marks each experimental radio (`[[experimental]]`) as radios.json `experimental`, puts its note in place of the
  board's bring-up notice, and fails the build if site/i18n lacks the note in a language or its English differs
- builds the shared Satellite TLE page at `tools/satellite/index.html` in the same shell. The front page links it, and
  the flasher offers it after an update, so a radio with the satellite feature gets new satellite data without new
  firmware. Its Load latest TLEs button reads the AMSAT daily bulletin from `../../api/amsat-tle` (`data-amsat-api`)
  and PE0SAT's amateur list from `../../api/pe0sat-tle` (`data-pe0sat-api`), and keeps the newest TLE per satellite.
  On the tinker host these are `/crucible/api/amsat-tle` and `/crucible/api/pe0sat-tle`: GET-only proxies in Caddy
  that send no visitor headers. PE0SAT (`http://tle.pe0sat.nl/kepler/amateur.txt`) serves HTTP only; the proxy gives the
  page HTTPS. The page
  allows requests to this site only. The satellite frequencies are the page's own table, not a download (it matches
  `core/satellite/frequency.c`; its listen-only and six-digit satellites need firmware with satellite protocol 8)
- builds the shared Voice prompts page at `tools/voice/index.html` in the same shell. The front page links it. A
  user picks a `.cvp` file, or a pack from the releases; the page checks it and loads it over USB (voice-prompts.md
  7.1). The tool copies each release's `voice/*.cvp` (checked against `SHA256SUMS`, `build.json` and the pack's own
  CRCs) to `releases/<tag>/voice/` and lists them in `releases/voice.json` (`voice-packs/1`): one entry per language
  and pack name, the newest version, a full release's copy before a test release's. With no release pack, the
  page's `data-packs` stays unset and it offers the file picker alone
- puts a menu in every page's band: Codeplug (`channels/index.html`), Satellites, Voice, Tools, Try it and Docs; the mark leads home
- builds the Tools page at `tools/index.html` (`site/crucible/tools/`): the browser tools, then each desktop tool of
  `tools.toml` with its downloads ([Desktop tools](#desktop-tools)). The front page links it. The page shows a tool's
  download links, release page and tag only when this build checked its release on GitHub against the files, sizes
  and SHA-256 sums `tools.toml` pins (the API's asset digests; it never downloads a tool). A pin that differs fails
  the build. With no release yet, or with `--no-github`, the page fails closed: no link to the release or its files
- builds the shared Codeplug Editor at `channels/index.html` in the same shell, titled Codeplug. The front page links
  it. The editor's root carries three switches: `data-targets="all"` checks each channel on every Crucible radio
  (the editor's **Made for** picker, read from `radios.json` `codeplug.profiles`), and offers only the channel modes
  and systems a Crucible radio runs, so no trunking, even with no radio picked; `data-update="off"` drops the offer
  of RadioFoundry releases after a read; `data-rid="file"` builds the DMR ID database from a `user.csv` file only,
  since the RadioID API needs a proxy the page's policy does not allow. A new channel from a CSV table needs a
  usable explicit TX frequency to transmit. The import report identifies the rows imported as receive-only
- adds the codeplug-only radios of crucible.toml `[[editor.radios]]` to the editor, as radios.json `editor`: radios
  the editor reads and writes, and offers in **Made for**, that Crucible builds no image for. Each one reuses the
  codeplug profile of a radio in `[radios]` (`like`), with its own debug link names, codeplug end and switches off.
  The flasher reads radios.json `radios` only, so it never offers one; no release, CI build or install card has one
- builds the Try Crucible page at `try/index.html`: the emulator (`tools/crucible_emulator.py`), the radios' own menus as
  WebAssembly, one module for each radio with a `site/crucible/radios/<id>/emulator.toml`. It needs Zig (on `PATH`, or
  `--with ziglang`), so a full site build does. The page shows no terms first, works in every browser, and is the only
  one whose policy lets WebAssembly run. Its photos are in `site/crucible/emulator/photos` (`tools/emulator_photo.py`
  cuts them out; [CREDITS.md](CREDITS.md)); a radio without one is drawn
- fails the build if a page links to a local file that is not there

The look lives in `site/crucible/` (`crucible.css`, the self-hosted Barlow Condensed heading face, OFL-1.1). It loads
after the shared stylesheets and changes no markup, so upstream's flasher keeps merging. The design record is
`DESIGN.md`; the product notes behind it are `PRODUCT.md`.

### News

The front page shows a list of news posts, newest first. Add one post for each release or other change that users
see. A post is one Markdown file in `site/crucible/news/`, named `YYYY-MM-DD-slug.md` (the slug is lowercase letters,
digits and hyphens):

```
<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 David Behnke -->
---
date: 2026-11-27
title: A fifth radio and the NXDN radio default
release: crucible-4e24a5e1-8a658d0d-261127-2
seq: 1
---
The post body, in Markdown.
```

| Key | Need | Use |
|-----|------|-----|
| `date` | yes | The same date as the file name. |
| `title` | yes | 1 to 10 words. |
| `release` | no | The release tag. The post links to that GitHub release. |
| `seq` | no | The order of posts on the same date. The highest number shows first. |

The body is CommonMark, plus tables. Raw HTML is shown as text. The ADR 001 word rules apply to the title (no banned word), not to
the body.

To name a radio, write `{{boards/<id>}}` in the title or the body, with the radio's folder name under `boards/`. The
build puts in the radio's maker and model as the front page's radio list shows them. An id that is not a Crucible radio fails the build. The title's 10 words are counted
after the name is put in. Do not type a radio's name in a post: `tools/check_generic.py` refuses it.

The build (`tools/crucible_site.py`) puts the newest five posts in `index.html`, so they show without JavaScript. It
writes all the posts to `data/news.json` (`crucible-news/1`: `first`, then `posts` with `id`, `date`, `title`,
`release` and `html`) and an Atom feed to `news.xml`. When there are more than five posts, a More news button loads
five more on each press and goes away after the last one. Each post has the anchor `#news-<date>-<slug>`; a link to
an older post loads it. `--self-test` checks the posts. Rebuild and deploy the site after you add a post.

Documentation for testers: the [usage and testing guide](docs/kf8sfork/README.md) and the
[changelog](docs/kf8sfork/CHANGELOG.md).

## Test links

A test link sends a tester to one exact image without **Show test releases**:
`<flasher>test/<version>/<slug>/`, for example `https://tinker.wc8mi.net/crucible/test/v0.15.1/dm32/` for the
DM-32UV's normal image of v0.15.1. The slug is the board, then the image when it is not the normal one, then each
build option value (`dm32-hotspot`, `mduv380-10w`). The page says Test release, the version, radio, image, build and
SHA-256, the steps to test, where to report, and how to return to the newest full release. Its Update button goes
through the front page's browser gate and terms and keeps the link (`update.html?test=<version>/<slug>`).

| Part | What |
|---|---|
| `site/crucible/test-links.toml` | The catalog, the trusted source: each `[[link]]` pins release, board, options, image (variant), commit and the SHA-256 of the image and its manifest. `[[release]] unlisted = true` makes a release link-only |
| `tools/crucible_testlinks.py` | `add` (reads the package, checks its sidecar and SHA256SUMS, pins the one matching image), `list`, `url` (the link and a message to paste), `withdraw`, `--self-test` |
| `tools/crucible_site.py` | Writes `test/<version>/<slug>/index.html` and `link.json`. Refuses a pinned image that changed, is ambiguous or is missing from a package it has. A package not in the build is no error: the page says STOP, the firmware is not here |
| `site/static/js/flasher/testlink.js` | The update page with `?test=`: reads only this site's `test/<id>/link.json`, offers that one image, checks the radio read, its options and image against the link and the downloaded bytes against the pins. Any difference is a STOP with the way back; never another version, never a URL from the address, nothing stored |

The normal steps stay: the backup offer, the older-version caution and its box, the image change warning and its
box, and the write's own radio check.

**Make and send a link.**

```
python3 tools/crucible_testlinks.py add --package ~/src/crucible-release-pkg/v0.15.1/crucible-v0.15.1.zip \
    --board dm32 --title "DMR transmit audio level, revision 2" --test "Make DMR calls ..." [--test ...] \
    [--variant hotspot] [--option POWER=10w] [--feedback <issue or PR URL>] [--unlisted]
python3 tools/crucible_testlinks.py url v0.15.1/dm32        # the link and a message to paste
```

Commit the catalog through a pull request. Build the site with `--package` for every local ZIP a link names (the
link's page otherwise says the firmware is not here), read the page, then deploy. A feedback link must go to this
repository or the community; without one the page uses the issue chooser.

**Who sees it.** A test link is not a secret and not access control. Anyone who has the link, or guesses it (the
paths are plain), can open the page and install the image. The catalog is in this public repository, so anyone who
reads the source can find every link, and a link-only release's files are on the public site at their link's path.
What a link changes is discovery on the site: the site lists it nowhere (not the front page, the news, the feed, the
docs or the compatibility page), and the build never serves the catalog itself (`crucible_site.py` leaves out every
`*.toml` and backup file under `site/crucible/` and fails if one reaches the served folder). A listed release stays
where it is (v0.15.1 is still a test release under **Show test releases**). A link-only release (`--unlisted`) is a
local package only: it stays out of `releases/index.json`, the voice packs, the docs and the compatibility page, and
its files sit beside its link. A GitHub release cannot be link-only (GitHub lists it); the build refuses that. Do not
use a test link for anything that must stay private.

`add` and `withdraw` write the catalog only after the whole new catalog reads back valid (a hidden file beside it,
then one rename), so a refused command (a foreign `--feedback` link, an unknown option or image) leaves it byte for
byte.

**Retire a link.** `python3 tools/crucible_testlinks.py withdraw <version>/<slug> --note "<why>"`, commit, rebuild,
deploy. The page and the update page then say STOP with the note and offer no image; a link-only release's files
leave the site. Withdraw a link before you remove its package from the build. Never rebuild a version under a
link: make a new version and a new link (`add` refuses a second link for the same folder).

## Documentation

The site's `docs/` folder (`/crucible/docs/`) is Crucible's own user documentation and FAQ: static pages, a search over
a JSON index the build writes, and nothing loaded from another site. Pages read without JavaScript; search and the
theme switch need it. `tools/crucible_site.py` builds it with the rest of the site (`--docs-only` builds only it, to
`<out>/docs/`), through `tools/crucible_docs.py`.

| File | What |
|---|---|
| `site/crucible/docs/*.md` | One page each. Front matter: `title`, `group` (a `[nav] groups` entry), `order`, `requires`, `summary` |
| `site/crucible/docs/docs.toml` | The groups, the internal switches with a reason each, short feature names, names of switched-off features, stale-fact patterns |
| `site/crucible/docs/ste.toml` | The STE rules and word lists the lint reads |
| `site/crucible/docs.css`, `docs.js` | The layout (DESIGN.md's look, set for reading) and the search |

The pages are Crucible's own, written for Crucible's radios and the features Crucible turns on. RadioFoundry's
`docs/user` is a fact source, never copied. Page bodies are English only; the site has no translation of them.

**Switches are the backbone.** The build reads each radio's effective switches (`make print-config`, after
`config/crucible.mk`) and the release manifests. From them it writes the **Features** page, the **Radios** page and
the switch changes between releases. `requires: X Y` names the switches a page describes (`none` for a page that
describes none); a `<!-- requires: X -->` line under a heading does the same for that section. A page or section
limited to some radios gets a note that names them. The audit checks coverage both ways: every switch a page names is
on for at least one radio, and every switch that is on is named by a page or listed in `docs.toml [internal]` with a
reason. A new upstream switch that Crucible turns on fails the build until a page or the allowlist covers it.

**Placeholders.** `{{boards/<id>}}` is a radio's maker and model, `{{radios}}` all of them, `{{latest}}` the newest
release, `{{project.<key>}}` a crucible.toml value. Don't type radio names, versions or radio counts: the audit
refuses them (`check_generic` patterns and `docs.toml [stale]`). `<!-- spec: docs/spec/x.md#anchor -->` records the
spec a section follows; the audit checks that it exists.

**Unconfirmed facts.** `<!-- unsure: <question> -->` after a statement marks it as not yet confirmed on a radio. The
build lists each one and does not fail; `python3 tools/crucible_docs.py --unsure` prints them. Remove the comment when
a person confirms the statement, or correct the statement.

**STE.** Pages follow ASD-STE100 for the forms a program can check (`tools/ste_lint.py`, rules in `ste.toml`):
sentences of at most 20 words in a numbered step and 25 elsewhere, paragraphs of at most six sentences, active voice,
no -ing verb forms or contractions, approved words, no phrasal verbs, one name for one thing. The ADR 001 words
(flash, bootloader, DFU, stock, codeplug, beta, upgrade, OEM) and the names of switched-off features fail the same
way. Text in `code` and **bold** is a technical name (a key, a menu, a field): the word checks skip it. The lint
cannot judge meaning: an approved word in an unapproved sense, an unclear sentence or a word missing from the lists
passes, so a person still reads every page.

The audit also fails on a broken link or anchor, a page that did not build and an unknown placeholder. It runs in
`tools/ci.sh` (the site step) and in every site build. Rebuild, read and deploy the documentation with each release
([Publishing a release](#publishing-a-release)).

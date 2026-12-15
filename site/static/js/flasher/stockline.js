// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Only a listed version is a hint. A stock file's name here is the registry's hash match, never a user filename.
// Match the longest version first because a 10W version can contain the entire 5 W version after its prefix.
export function stockPower(versions, known) {
	if (!known || !versions?.length) return null;
	const label = known.replace(/\b10 W /, "10W ");
	const version = versions.reduce((best, v) => (label === v || label.endsWith(` ${v}`)) && v.length > best.length ? v : best, "");
	if (!version || (!version.startsWith("10W ") && label.endsWith(`10W ${version}`))) return null;
	return { version, power: version.startsWith("10W ") ? "10w" : "5w" };
}

// The artifact to be written and the label evidence offered alongside it. Only the manifest can establish the
// power of a Crucible image. A stock release's version gives an advisory hint even for a known restore file.
export function powerCheck(option, { chosen, manifest, versions, stockVersion, restoreVersion, restore = false }) {
	if (!option) return null;
	const hint = stockPower(versions, restore ? restoreVersion : stockVersion);
	const image = manifest?.build_options?.[option.name];
	const expected = restore ? hint?.power : image || chosen;
	const power = option.values.find((v) => v.id === expected)?.title || null;
	return {
		power,
		verified: !restore && !!image,
		hint,
		mismatch: !restore && !!hint && hint.power !== expected,
		wrongImage: !restore && (!power || !chosen || (image ? chosen !== image : !manifest?.dev_build)),
	};
}

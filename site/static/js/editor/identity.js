// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// A chip UID that tells radios apart, else null: some flash chips answer a UID request with all ones or zeros
// (the first word may be mixed with the rest)
export function usableUid(uid) {
	return uid && !/^.{8}(f{16}|0{16})$/i.test(uid) ? uid : null;
}

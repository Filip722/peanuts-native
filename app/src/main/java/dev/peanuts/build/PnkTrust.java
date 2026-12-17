// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 davdxpx

package dev.peanuts.build;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import dev.peanuts.app.Prefs;
import dev.peanuts.app.Streams;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.io.InputStream;

/**
 * The app's `.pnk` trust: the official root key and the root-signed delegation and revocation lists in assets/pnk-trust,
 * handed to the native verifier once per process before the first kit is probed. Kits signed through the chain then show as
 * Official or Trusted creator; without the files every signed kit stays tier 2, as before.
 * Rollback: the highest serial of each list the verifier accepted is kept here, and an older list is refused next time.
 */
public final class PnkTrust {
    static final String DIR = "pnk-trust/";
    private static final String PREFS = "pnk_trust";
    private static boolean done;

    private PnkTrust() {}

    public static synchronized void ensure(Context c) {
        if (done || !PnkNative.load()) return;
        done = true;
        SharedPreferences p = Prefs.open(c, PREFS);
        long minDelegations = p.getLong("delegations_serial", 0);
        long minRevocations = p.getLong("revocations_serial", 0);
        String json = PnkNative.setTrust(
                asset(c, "root_keys.toml"), asset(c, "delegations.toml"), asset(c, "revocations.toml"),
                minDelegations, minRevocations);
        try {
            JSONObject o = new JSONObject(json);
            if (!o.optBoolean("ok", false)) {
                Log.w("PnkTrust", "kit trust refused, every kit counts as unsigned: " + o.optString("error", json));
                return;
            }
            p.edit()
                    .putLong("delegations_serial", Math.max(minDelegations, o.optLong("delegations_serial", 0)))
                    .putLong("revocations_serial", Math.max(minRevocations, o.optLong("revocations_serial", 0)))
                    .commit();
        } catch (JSONException | RuntimeException e) {   // a null answer as well: every kit then counts as unsigned
            Log.w("PnkTrust", "kit trust: unreadable answer " + json);
        }
    }

    /** An optional trust file from the APK; null when it is not bundled */
    private static byte[] asset(Context c, String name) {
        try (InputStream in = c.getAssets().open(DIR + name)) {
            return Streams.readAll(in);
        } catch (IOException e) {
            return null;
        }
    }
}

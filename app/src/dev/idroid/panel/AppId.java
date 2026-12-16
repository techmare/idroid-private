// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

/**
 * The application ID, from which the app derives what must differ between two installed builds:
 * its providers' authorities, the GPU host's socket and its intents' actions. A build with
 * IDROID_APP_ID (scripts/build-apk.sh) compiles a generated copy of this class in its place.
 */
final class AppId {
    static final String ID = "dev.idroid.panel";

    private AppId() {}
}

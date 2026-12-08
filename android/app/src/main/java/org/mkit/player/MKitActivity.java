// SPDX-License-Identifier: GPL-3.0-or-later
package org.mkit.player;

import org.libsdl.app.SDLActivity;

/** Loads SDL3 and libmain.so, which is mkit-sdl built for Android. */
public class MKitActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }
}

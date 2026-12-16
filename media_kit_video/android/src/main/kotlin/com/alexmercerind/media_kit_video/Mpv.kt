/**
 * This file is a part of media_kit (https://github.com/media-kit/media-kit).
 *
 * Copyright © 2021 & onwards, Hitesh Kumar Saini <saini123hitesh@gmail.com>.
 * All rights reserved.
 * Use of this source code is governed by MIT license that can be found in the LICENSE file.
 */
package com.alexmercerind.media_kit_video

internal object Mpv {
    init {
        System.loadLibrary("media_kit_video")
    }

    /** Clears the wakeup callback of the mpv_handle, then makes its player quit. */
    @JvmStatic
    external fun detach(handle: Long)
}

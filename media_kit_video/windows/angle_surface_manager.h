// This file is a part of media_kit
// (https://github.com/media-kit/media-kit).
//
// Copyright © 2021 & onwards, Hitesh Kumar Saini <saini123hitesh@gmail.com>.
// All rights reserved.
// Use of this source code is governed by MIT license that can be found in the
// LICENSE file.

#ifndef ANGLE_SURFACE_MANAGER_H_
#define ANGLE_SURFACE_MANAGER_H_

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <EGL/eglplatform.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>

#include <Windows.h>

#include <d3d.h>
#include <d3d11.h>
#include <wrl.h>

#include "utils.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

// |ANGLESurfaceManager| provides an abstraction around ANGLE to easily draw
// OpenGL ES 2.0 content & read as D3D 11 texture using shared |HANDLE|.
// * |Draw|: Renders into a free back buffer, without blocking |Read|, then
//           publishes it as the newest frame.
// * |Read|: Copies the newest frame to the D3D 11 texture behind |handle|.
//
// Each instance draws on an EGL display backed by a D3D 11 device of its own
// (taken from a pool of such displays), so instances can draw on different
// threads at once; a second D3D 11 device does |Read|'s copy. When no such
// display can be created, the instance falls back to ANGLE's default display,
// shared by all such instances, & serializes its EGL & GL work on
// |shared_display_mutex_|.

// A large part of implementation is inspired from Flutter.
// https://github.com/flutter/engine/blob/master/shell/platform/windows/angle_surface_manager.h

class ANGLESurfaceManager {
 public:
  const int32_t width() const { return width_; }
  const int32_t height() const { return height_; }
  const HANDLE handle() const { return handle_; }

  ANGLESurfaceManager(int32_t width, int32_t height);

  ~ANGLESurfaceManager();

  void SetSize(int32_t width, int32_t height);

  void Draw(std::function<void()> callback);

  void Read();

  // Runs |callback| with the EGL context current, e.g. to create or free the
  // libmpv render context.
  void WithContext(std::function<void()> callback);

 private:
  static constexpr int32_t kBufferCount = 3;
  static_assert(kBufferCount >= 3,
                "|AcquireBuffer| needs a buffer besides |latest_| & "
                "|last_read_|.");

  struct DeviceDisplay {
    ID3D11Device* d3d_11_device;
    EGLDeviceEXT egl_device;
    EGLDisplay display;
  };

  struct BackBuffer {
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
    HANDLE handle = nullptr;
    EGLSurface surface = EGL_NO_SURFACE;
  };

  std::unique_lock<std::mutex> LockSharedDisplay();

  int32_t AcquireBuffer();

  void Publish(int32_t index);

  void Create();

  void CleanUp(bool release_context);

  bool CreateD3DTexture();

  bool CreateSharedTexture(const D3D11_TEXTURE2D_DESC& desc,
                           Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
                           HANDLE* handle);

  bool CreateEGLDisplay();

  bool CreateDeviceDisplay();

  bool CreateDefaultDisplay();

  void PoolDeviceDisplay();

  void ReleaseDeviceDisplay();

  bool CreateAndBindEGLSurface();

  int32_t width_ = 1;
  int32_t height_ = 1;
  HANDLE handle_ = nullptr;

  // Guards |buffers_| contents, |latest_| & |last_read_| between |Draw| (render
  // thread), |Read| (Flutter's raster thread) & |Create| (resize).
  std::mutex buffers_mutex_;
  BackBuffer buffers_[kBufferCount];
  // Newest fully drawn buffer, or -1.
  int32_t latest_ = -1;
  // Buffer last copied by |Read|; its copy may still be in flight on the GPU,
  // so |Draw| does not reuse it until another buffer has been read.
  int32_t last_read_ = -1;

  // D3D 11 device of |Read|'s copy & of the shared textures.
  ID3D11Device* d3d_11_device_ = nullptr;
  ID3D11DeviceContext* d3d_11_device_context_ = nullptr;
  Microsoft::WRL::ComPtr<ID3D11Texture2D> d3d_11_texture_2D_;
  // D3D 11 device behind this instance's own EGL display, if any.
  ID3D11Device* angle_d3d_11_device_ = nullptr;
  EGLDeviceEXT egl_device_ = EGL_NO_DEVICE_EXT;
  bool owns_display_ = false;
  // ANGLE
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLConfig config_ = nullptr;

  static constexpr EGLint kEGLConfigurationAttributes[] = {
      EGL_RED_SIZE,   8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE,    8,
      EGL_ALPHA_SIZE, 8, EGL_DEPTH_SIZE, 8, EGL_STENCIL_SIZE, 8,
      EGL_NONE,
  };
  static constexpr EGLint kEGLContextAttributes[] = {
      EGL_CONTEXT_CLIENT_VERSION,
      2,
      EGL_NONE,
  };
  static constexpr EGLint kD3D11DisplayAttributes[] = {
      EGL_PLATFORM_ANGLE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
      EGL_PLATFORM_ANGLE_ENABLE_AUTOMATIC_TRIM_ANGLE,
      EGL_TRUE,
      EGL_NONE,
  };
  static constexpr EGLint kD3D11_9_3DisplayAttributes[] = {
      EGL_PLATFORM_ANGLE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
      EGL_PLATFORM_ANGLE_MAX_VERSION_MAJOR_ANGLE,
      9,
      EGL_PLATFORM_ANGLE_MAX_VERSION_MINOR_ANGLE,
      3,
      EGL_PLATFORM_ANGLE_ENABLE_AUTOMATIC_TRIM_ANGLE,
      EGL_TRUE,
      EGL_NONE,
  };
  static constexpr EGLint kD3D9DisplayAttributes[] = {
      EGL_PLATFORM_ANGLE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_TYPE_D3D9_ANGLE,
      EGL_PLATFORM_ANGLE_DEVICE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_DEVICE_TYPE_HARDWARE_ANGLE,
      EGL_NONE,
  };
  static constexpr EGLint kWrapDisplayAttributes[] = {
      EGL_PLATFORM_ANGLE_TYPE_ANGLE,
      EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE,
      EGL_PLATFORM_ANGLE_ENABLE_AUTOMATIC_TRIM_ANGLE,
      EGL_TRUE,
      EGL_NONE,
  };

  static std::mutex shared_display_mutex_;
  // All guarded by |shared_display_mutex_|.
  static int32_t shared_display_users_;
  static std::vector<DeviceDisplay> idle_device_displays_;
  static bool device_displays_failed_;
};

#endif  // ANGLE_SURFACE_MANAGER_H_

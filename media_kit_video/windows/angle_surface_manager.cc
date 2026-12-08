// This file is a part of media_kit
// (https://github.com/media-kit/media-kit).
//
// Copyright © 2021 & onwards, Hitesh Kumar Saini <saini123hitesh@gmail.com>.
// All rights reserved.
// Use of this source code is governed by MIT license that can be found in the
// LICENSE file.
#include "angle_surface_manager.h"

#include <iostream>

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")

#define FAIL(message)                                                 \
  std::cout << "media_kit: ANGLESurfaceManager: Failure: " << message \
            << std::endl;                                             \
  return false

#define CHECK_HRESULT(message) \
  if (FAILED(hr)) {            \
    FAIL(message);             \
  }

std::mutex ANGLESurfaceManager::shared_display_mutex_;

int32_t ANGLESurfaceManager::shared_display_users_ = 0;

std::vector<ANGLESurfaceManager::DeviceDisplay>
    ANGLESurfaceManager::idle_device_displays_;

bool ANGLESurfaceManager::device_displays_failed_ = false;

namespace {

HRESULT CreateD3DDevice(ID3D11Device** device,
                        ID3D11DeviceContext** context,
                        UINT flags) {
  // NOTE: Not enabling Feature Level 12. It crashes directly on Windows 7.
  const auto feature_levels = {
      D3D_FEATURE_LEVEL_11_0,
      D3D_FEATURE_LEVEL_10_1,
      D3D_FEATURE_LEVEL_10_0,
      D3D_FEATURE_LEVEL_9_3,
  };

  IDXGIAdapter* adapter = nullptr;
  D3D_DRIVER_TYPE driver_type = D3D_DRIVER_TYPE_UNKNOWN;

  // NOTE: Automatically selecting adapter on Windows 10 RTM or greater.
  if (Utils::IsWindows10RTMOrGreater()) {
    adapter = NULL;
    driver_type = D3D_DRIVER_TYPE_HARDWARE;
  } else {
    IDXGIFactory* dxgi = nullptr;
    ::CreateDXGIFactory(__uuidof(IDXGIFactory), (void**)&dxgi);
    // As far as my experience goes, this is the safest approach. Passing NULL
    // (so-called default) seems to cause issues on Windows 7 or maybe some
    // older graphics drivers. First adapter is the default.
    // D3D_DRIVER_TYPE_UNKNOWN| must be passed with manual adapter selection.
    dxgi->EnumAdapters(0, &adapter);
    dxgi->Release();
  }

  auto hr = ::D3D11CreateDevice(
      adapter, driver_type, 0, flags, feature_levels.begin(),
      static_cast<UINT>(feature_levels.size()), D3D11_SDK_VERSION, device, 0,
      context);
  if (adapter != nullptr) {
    adapter->Release();
  }
  if (SUCCEEDED(hr)) {
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device = nullptr;
    auto dxgi_device_success =
        (*device)->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi_device);
    if (SUCCEEDED(dxgi_device_success) && dxgi_device != nullptr) {
      dxgi_device->SetGPUThreadPriority(5);  // Must be in interval [-7, 7].
    }
  }
  return hr;
}

}  // namespace

ANGLESurfaceManager::ANGLESurfaceManager(int32_t width, int32_t height)
    : width_(width), height_(height) {
  std::lock_guard<std::mutex> lock(shared_display_mutex_);
  try {
    Create();
  } catch (...) {
    // The destructor will not run, so free (or pool) what |Create| got.
    CleanUp(true);
    throw;
  }
}

ANGLESurfaceManager::~ANGLESurfaceManager() {
  std::lock_guard<std::mutex> lock(shared_display_mutex_);
  CleanUp(true);
}

void ANGLESurfaceManager::SetSize(int32_t width, int32_t height) {
  if (width == width_ && height == height_) {
    return;
  }
  auto lock = LockSharedDisplay();
  width_ = width;
  height_ = height;
  Create();
}

void ANGLESurfaceManager::Draw(std::function<void()> callback) {
  auto lock = LockSharedDisplay();
  auto index = AcquireBuffer();
  auto surface = buffers_[index].surface;
  eglMakeCurrent(display_, surface, surface, context_);
  callback();
  // The frame must be complete on ANGLE's device before |Read| copies it on
  // |d3d_11_device_|.
  glFinish();
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  Publish(index);
}

void ANGLESurfaceManager::Read() {
  // Flutter's raster thread never waits: while |Create| rebuilds the buffers
  // it skips the copy & keeps showing the previous frame.
  std::unique_lock<std::mutex> lock(buffers_mutex_, std::try_to_lock);
  if (lock.owns_lock() && latest_ >= 0 && latest_ != last_read_ &&
      d3d_11_device_context_ != nullptr) {
    d3d_11_device_context_->CopyResource(d3d_11_texture_2D_.Get(),
                                         buffers_[latest_].texture.Get());
    d3d_11_device_context_->Flush();
    last_read_ = latest_;
  }
}

void ANGLESurfaceManager::WithContext(std::function<void()> callback) {
  auto lock = LockSharedDisplay();
  auto surface = buffers_[0].surface;
  eglMakeCurrent(display_, surface, surface, context_);
  callback();
  eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
}

std::unique_lock<std::mutex> ANGLESurfaceManager::LockSharedDisplay() {
  return owns_display_ ? std::unique_lock<std::mutex>()
                       : std::unique_lock<std::mutex>(shared_display_mutex_);
}

int32_t ANGLESurfaceManager::AcquireBuffer() {
  std::lock_guard<std::mutex> lock(buffers_mutex_);
  auto index = 0;
  // Three buffers leave at least one that is neither |latest_| nor
  // |last_read_|.
  while (index == latest_ || index == last_read_) {
    index++;
  }
  return index;
}

void ANGLESurfaceManager::Publish(int32_t index) {
  std::lock_guard<std::mutex> lock(buffers_mutex_);
  latest_ = index;
}

void ANGLESurfaceManager::Create() {
  // Keeps |Read| off the textures while they are being replaced.
  std::lock_guard<std::mutex> lock(buffers_mutex_);
  CleanUp(false);
  latest_ = -1;
  last_read_ = -1;
  if (!CreateD3DTexture()) {
    throw std::runtime_error("Unable to create Windows Direct3D device.");
    return;
  }
  if (!CreateEGLDisplay()) {
    throw std::runtime_error("Unable to create ANGLE EGL display.");
    return;
  }
  if (!CreateAndBindEGLSurface()) {
    throw std::runtime_error("Unable to create ANGLE EGL surface.");
    return;
  }
  if (handle_ == nullptr) {
    throw std::runtime_error("Unable to retrieve Direct3D shared HANDLE.");
    return;
  }
}

void ANGLESurfaceManager::CleanUp(bool release_context) {
  if (display_ != EGL_NO_DISPLAY) {
    eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
  }
  for (auto& buffer : buffers_) {
    if (display_ != EGL_NO_DISPLAY && buffer.surface != EGL_NO_SURFACE) {
      eglDestroySurface(display_, buffer.surface);
    }
    buffer.surface = EGL_NO_SURFACE;
    buffer.texture = nullptr;
    buffer.handle = nullptr;
  }
  d3d_11_texture_2D_ = nullptr;
  handle_ = nullptr;
  if (release_context) {
    if (display_ != EGL_NO_DISPLAY && context_ != EGL_NO_CONTEXT) {
      eglDestroyContext(display_, context_);
    }
    context_ = EGL_NO_CONTEXT;
    if (owns_display_) {
      PoolDeviceDisplay();
    } else if (display_ != EGL_NO_DISPLAY) {
      if (shared_display_users_ == 1) {
        eglTerminate(display_);
      }
      shared_display_users_--;
    }
    display_ = EGL_NO_DISPLAY;
    // Release D3D device & context if the instance is being destroyed.
    if (d3d_11_device_context_) {
      d3d_11_device_context_->Release();
      d3d_11_device_context_ = nullptr;
    }
    if (d3d_11_device_) {
      d3d_11_device_->Release();
      d3d_11_device_ = nullptr;
    }
  }
}

bool ANGLESurfaceManager::CreateD3DTexture() {
  if (d3d_11_device_ == nullptr) {
    auto hr = CreateD3DDevice(&d3d_11_device_, &d3d_11_device_context_, 0);
    CHECK_HRESULT("D3D11CreateDevice");
  }

  auto level = d3d_11_device_->GetFeatureLevel();
  std::cout << "media_kit: ANGLESurfaceManager: Direct3D Feature Level: "
            << (((unsigned)level) >> 12) << "_"
            << ((((unsigned)level) >> 8) & 0xf) << std::endl;
  auto d3d11_texture2D_desc = D3D11_TEXTURE2D_DESC{0};
  d3d11_texture2D_desc.Width = width_;
  d3d11_texture2D_desc.Height = height_;
  d3d11_texture2D_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  d3d11_texture2D_desc.MipLevels = 1;
  d3d11_texture2D_desc.ArraySize = 1;
  d3d11_texture2D_desc.SampleDesc.Count = 1;
  d3d11_texture2D_desc.SampleDesc.Quality = 0;
  d3d11_texture2D_desc.Usage = D3D11_USAGE_DEFAULT;
  d3d11_texture2D_desc.BindFlags =
      D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  d3d11_texture2D_desc.CPUAccessFlags = 0;
  d3d11_texture2D_desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;

  // ANGLE draws into the internal back buffers; |Read| copies the newest one
  // into the public texture behind |handle_|, which Flutter samples.
  for (auto& buffer : buffers_) {
    if (!CreateSharedTexture(d3d11_texture2D_desc, buffer.texture,
                             &buffer.handle)) {
      return false;
    }
  }
  return CreateSharedTexture(d3d11_texture2D_desc, d3d_11_texture_2D_,
                             &handle_);
}

bool ANGLESurfaceManager::CreateSharedTexture(
    const D3D11_TEXTURE2D_DESC& desc,
    Microsoft::WRL::ComPtr<ID3D11Texture2D>& texture,
    HANDLE* handle) {
  auto hr = d3d_11_device_->CreateTexture2D(&desc, nullptr, &texture);
  CHECK_HRESULT("ID3D11Device::CreateTexture2D");
  auto resource = Microsoft::WRL::ComPtr<IDXGIResource>{};
  hr = texture.As(&resource);
  CHECK_HRESULT("ID3D11Texture2D::As");
  // Retrieve the shared |HANDLE| for interop.
  hr = resource->GetSharedHandle(handle);
  CHECK_HRESULT("IDXGIResource::GetSharedHandle");
  return true;
}

bool ANGLESurfaceManager::CreateEGLDisplay() {
  if (display_ == EGL_NO_DISPLAY) {
    if (CreateDeviceDisplay()) {
      owns_display_ = true;
      std::cout << "media_kit: ANGLESurfaceManager: Using own EGL display."
                << std::endl;
    } else {
      display_ = EGL_NO_DISPLAY;
      ReleaseDeviceDisplay();
      if (!CreateDefaultDisplay()) {
        display_ = EGL_NO_DISPLAY;
        return false;
      }
      shared_display_users_++;
    }
  }
  return true;
}

bool ANGLESurfaceManager::CreateDeviceDisplay() {
  if (device_displays_failed_) {
    return false;
  }
  if (!idle_device_displays_.empty()) {
    auto pooled = idle_device_displays_.back();
    idle_device_displays_.pop_back();
    angle_d3d_11_device_ = pooled.d3d_11_device;
    egl_device_ = pooled.egl_device;
    display_ = pooled.display;
    return true;
  }
  auto create_device = reinterpret_cast<PFNEGLCREATEDEVICEANGLEPROC>(
      eglGetProcAddress("eglCreateDeviceANGLE"));
  auto get_platform_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
      eglGetProcAddress("eglGetPlatformDisplayEXT"));
  if (create_device == nullptr || get_platform_display == nullptr) {
    return false;
  }
  // Video support lets libmpv's d3d11 hwdec decode on this device.
  if (FAILED(CreateD3DDevice(
          &angle_d3d_11_device_, nullptr,
          D3D11_CREATE_DEVICE_BGRA_SUPPORT |
              D3D11_CREATE_DEVICE_VIDEO_SUPPORT))) {
    return false;
  }
  egl_device_ =
      create_device(EGL_D3D11_DEVICE_ANGLE, angle_d3d_11_device_, nullptr);
  if (egl_device_ == EGL_NO_DEVICE_EXT) {
    return false;
  }
  display_ = get_platform_display(EGL_PLATFORM_DEVICE_EXT, egl_device_, nullptr);
  if (display_ == EGL_NO_DISPLAY) {
    return false;
  }
  if (eglInitialize(display_, 0, 0) == EGL_FALSE) {
    // ANGLE keeps this display keyed by the device's address: leak the device
    // so no later device inherits it, & stop trying for this process.
    angle_d3d_11_device_ = nullptr;
    egl_device_ = EGL_NO_DEVICE_EXT;
    device_displays_failed_ = true;
    return false;
  }
  return true;
}

// ANGLE never deletes a display made from an EGL device & keys it by the
// device's address, so releasing the device would leak the display & let a new
// device at that address inherit it. Device displays are reused instead.
void ANGLESurfaceManager::PoolDeviceDisplay() {
  if (display_ != EGL_NO_DISPLAY) {
    idle_device_displays_.push_back(
        DeviceDisplay{angle_d3d_11_device_, egl_device_, display_});
    angle_d3d_11_device_ = nullptr;
    egl_device_ = EGL_NO_DEVICE_EXT;
  }
  ReleaseDeviceDisplay();
}

void ANGLESurfaceManager::ReleaseDeviceDisplay() {
  if (egl_device_ != EGL_NO_DEVICE_EXT) {
    auto release_device = reinterpret_cast<PFNEGLRELEASEDEVICEANGLEPROC>(
        eglGetProcAddress("eglReleaseDeviceANGLE"));
    if (release_device != nullptr) {
      release_device(egl_device_);
    }
    egl_device_ = EGL_NO_DEVICE_EXT;
  }
  if (angle_d3d_11_device_) {
    angle_d3d_11_device_->Release();
    angle_d3d_11_device_ = nullptr;
  }
}

bool ANGLESurfaceManager::CreateDefaultDisplay() {
  auto eglGetPlatformDisplayEXT =
      reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
          eglGetProcAddress("eglGetPlatformDisplayEXT"));
  if (eglGetPlatformDisplayEXT) {
    display_ = eglGetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE,
                                        EGL_DEFAULT_DISPLAY,
                                        kD3D11DisplayAttributes);
    if (eglInitialize(display_, 0, 0) == EGL_FALSE) {
      display_ = eglGetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE,
                                          EGL_DEFAULT_DISPLAY,
                                          kD3D11_9_3DisplayAttributes);
      if (eglInitialize(display_, 0, 0) == EGL_FALSE) {
        display_ = eglGetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE,
                                            EGL_DEFAULT_DISPLAY,
                                            kD3D9DisplayAttributes);
        if (eglInitialize(display_, 0, 0) == EGL_FALSE) {
          display_ = eglGetPlatformDisplayEXT(EGL_PLATFORM_ANGLE_ANGLE,
                                              EGL_DEFAULT_DISPLAY,
                                              kWrapDisplayAttributes);
          if (eglInitialize(display_, 0, 0) == EGL_FALSE) {
            FAIL("eglGetPlatformDisplayEXT");
          }
        }
      }
    }
  } else {
    FAIL("eglGetProcAddress");
  }
  return true;
}

bool ANGLESurfaceManager::CreateAndBindEGLSurface() {
  // Do not create |context_| again, likely due to |Resize|.
  if (context_ == EGL_NO_CONTEXT) {
    // First time from the constructor itself.
    auto count = 0;
    auto result = eglChooseConfig(display_, kEGLConfigurationAttributes,
                                  &config_, 1, &count);
    if (result == EGL_FALSE || count == 0) {
      FAIL("eglChooseConfig");
    }
    context_ = eglCreateContext(display_, config_, EGL_NO_CONTEXT,
                                kEGLContextAttributes);
    if (context_ == EGL_NO_CONTEXT) {
      FAIL("eglCreateContext");
    }
  }
  EGLint buffer_attributes[] = {
      EGL_WIDTH,          width_,         EGL_HEIGHT,         height_,
      EGL_TEXTURE_TARGET, EGL_TEXTURE_2D, EGL_TEXTURE_FORMAT, EGL_TEXTURE_RGBA,
      EGL_NONE,
  };
  for (auto& buffer : buffers_) {
    buffer.surface = eglCreatePbufferFromClientBuffer(
        display_, EGL_D3D_TEXTURE_2D_SHARE_HANDLE_ANGLE, buffer.handle, config_,
        buffer_attributes);
    if (buffer.surface == EGL_NO_SURFACE) {
      FAIL("eglCreatePbufferFromClientBuffer");
    }
  }
  return true;
}

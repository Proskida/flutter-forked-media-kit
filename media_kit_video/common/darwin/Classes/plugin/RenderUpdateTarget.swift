import Foundation

#if SWIFT_PACKAGE
  import Mpv
#endif

public protocol RenderUpdateReceiver: AnyObject {
  func onRenderUpdate()
}

// mpv calls the render update callback on its own thread, so a texture can be
// freed between the callback and the main-queue block it dispatches. The block
// holds this box instead, whose weak reference is nil once the texture is gone.
public final class RenderUpdateTarget {
  private weak var receiver: RenderUpdateReceiver?

  private init(_ receiver: RenderUpdateReceiver) {
    self.receiver = receiver
  }

  // Retained until `uninstall`, which runs after mpv stopped calling back:
  // mpv invokes the callback and replaces it under the same lock.
  public static func install(
    on renderContext: OpaquePointer?,
    for receiver: RenderUpdateReceiver
  ) -> Unmanaged<RenderUpdateTarget> {
    let target = Unmanaged.passRetained(RenderUpdateTarget(receiver))
    mpv_render_context_set_update_callback(
      renderContext,
      { (ctx) in
        guard let ctx = ctx else {
          return
        }
        let target = Unmanaged<RenderUpdateTarget>.fromOpaque(ctx)
          .takeUnretainedValue()
        DispatchQueue.main.async {
          target.receiver?.onRenderUpdate()
        }
      },
      target.toOpaque()
    )
    return target
  }

  public static func uninstall(
    _ target: Unmanaged<RenderUpdateTarget>?,
    from renderContext: OpaquePointer?
  ) {
    mpv_render_context_set_update_callback(renderContext, nil, nil)
    target?.release()
  }
}

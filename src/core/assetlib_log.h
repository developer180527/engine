#pragma once
// assetlib's messages, into the engine's log (WO-117).
//
// assetlib cannot link the engine, so it logs through a hook
// (assetlib/log.h). This sets the hook to write each message into the
// engine's log ring under assetlib's own tag ("AssetLib", "DDC",
// "MeshAsset"...), filtered by that tag's levels like any engine category.
// Called by the runtime at boot, by the cook service, and by the cook worker;
// calling it again is harmless.
namespace engine {
void routeAssetLibLog();
}

/* eng_header_check: the C API's headers compile as strict C99, alone and
 * together, and (with -Wpadded on GCC and Clang) no struct has implicit
 * padding, which every language binding would otherwise have to guess
 * (engine-api.md §3 rule 8). Compiled only; never run. WO-070.
 *
 * Every struct is named below: Clang lays out (and so reports padding in) only
 * the structs a translation unit uses. the eng_exports test
 * (scripts/check_eng_exports.py) fails if a header gains a struct this list lacks. */
#include <eng/eng_base.h>
#include <eng/eng_components.h>
#include <eng/eng_engine.h>
#include <eng/eng_window.h>
#include <eng/eng_world.h>
#include <eng/eng_input.h>
#include <eng/eng_physics.h>
#include <eng/eng_debug.h>
#include <eng/eng_audio.h>
#include <eng/eng_nav.h>
#include <eng/eng_anim.h>
#include <eng/eng_module.h>
#include <eng/eng_renderer.h>
#include <eng/eng_ui.h>
#include <eng/engine.h>

int eng_header_check_anchor(void);
int eng_header_check_anchor(void) {
    return (int)(0
        + sizeof(EngVec3)
        + sizeof(EngQuat)
        + sizeof(EngTransform)
        + sizeof(EngCamera)
        + sizeof(EngCharacterController)
        + sizeof(EngCharacterState)
        + sizeof(EngLight)
        + sizeof(EngMeshRenderer)
        + sizeof(EngRigidBody)
        + sizeof(EngCollisionEvents)
        + sizeof(EngContact)
        + sizeof(EngProviderChoice)
        + sizeof(EngEngineDesc)
        + sizeof(EngStepInfo)
        + sizeof(EngWindowCapabilities)
        + sizeof(EngDisplayMode)
        + sizeof(EngMonitorInfo)
        + sizeof(EngWindowDesc)
        + sizeof(EngWindowInfo)
        + sizeof(EngEvent)
        + sizeof(EngWorldDesc)
        + sizeof(EngTime)
        + sizeof(EngUiFrame)
        + sizeof(EngUiPanelDesc) + sizeof(EngUiImageDesc)
        + sizeof(EngFieldDesc)
        + sizeof(EngComponentDesc)
        + sizeof(EngQueryTerm)
        + sizeof(EngQueryDesc)
        + sizeof(EngQueryBatch)
        + sizeof(EngSystemContext)
        + sizeof(EngSystemDesc)
        + sizeof(EngChange)
        + sizeof(EngActionState)
        + sizeof(EngIntent)
        + sizeof(EngRay)
        + sizeof(EngRayHit)
        + sizeof(EngMaterialDesc)
        + sizeof(EngNavBuildDesc)
        + sizeof(EngPlayStart)
        + sizeof(EngAssetCounts)
        + sizeof(EngModuleDesc)
        + sizeof(EngSurfaceDesc)
        + sizeof(EngRenderView)
        + sizeof(EngDebugLine)
        + sizeof(EngFramePacket) + sizeof(EngUiBatch) + sizeof(EngUiChunk) + sizeof(EngUiAtlasPage)
        + sizeof(EngUiTexture) + sizeof(EngUiSurfaceImage) + sizeof(EngUiDrawList)
        + sizeof(EngPresentInfo)
        + sizeof(EngAssetBytes)
        + sizeof(EngRendererHost)
        + sizeof(EngRendererCreateDesc)
        + sizeof(EngRendererProvider)
        + sizeof(EngRendererPicking)
        + sizeof(EngRendererFrameStats)
        + sizeof(EngRendererStats)
        + sizeof(EngRendererCapture)
        + sizeof(EngRendererPresent)
        + sizeof(EngRendererReload));
}

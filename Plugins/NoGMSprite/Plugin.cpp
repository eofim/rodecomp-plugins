// Disable GM sprite (WARP: NoGMSprite).
//
// When the account id of a player actor is a GM account (IsMonsterJob(accountId), the client's GM-account test),
// CPc::LoadEquipAction and CPc::LoadEquipSprite ignore the real body action/sprite names and load the special
// operator (운영자) resources instead, so every GM shows up as the yellow GM character. This plugin replaces both
// functions with versions that drop that GM branch and always load the requested resource, so a GM is drawn as the
// normal job class. Nothing else is touched: the yellow name colour, the admin right-click menu and every other
// IsAdminAccount / IsMonsterJob check keep working, exactly like WARP's Disable GM sprite patch.
//
// Replaced exe functions (both standalone in the built exe, called from LoadEquipActions / LoadEquipSprites):
//   CPc::LoadEquipAction   keeps the trailing extent adjustment the original runs for every actor.
//   CPc::LoadEquipSprite
#include "RoPlugin.h"

#include "Contents/Actors/Pc.h"
#include "Contents/Jobs/JobNames.h"
#include "Client/Session/Session.h"
#include "Resource/ResourceMgr.h"
#include "Resource/Sprites/ActionResource.h"
#include "Resource/Sprites/SpriteResource.h"

namespace {
  const RoHostApi* g_host;

  // Stand-ins for the __thiscall members CPc::LoadEquipAction / CPc::LoadEquipSprite: same layout and convention,
  // with the IsMonsterJob (GM) branch removed so the normal job resource is always loaded.
  struct PcNoGMSprite : CPc {
    void LoadEquipAction(int slot, const char* name) {
      if (this->equipActions[slot]) {
        this->equipActions[slot]->Unlock();
      }

      this->equipActions[slot] = static_cast<CActRes*>(ResourceMgr::Instance().Load(name));

      if (this->equipActions[slot]) {
        this->equipActions[slot]->Lock();
      }

      if (this->equipActions.size() <= 1) {
        return;
      }

      CActRes* baseAction = static_cast<CActRes*>(this->equipActions[1]);
      if (!baseAction) {
        return;
      }

      const ActionFrame* baseFrame = &baseAction->Frame(0, 0);
      if (!baseFrame) {
        return;
      }

      const SpriteFrameCell* cell = &baseFrame->Cell(1);
      if (!cell) {
        return;
      }

      const int baseJob = JobNames::BaseJob(this->GetEffectiveJob(-1));
      const int costumeJob = this->GetBodyCostume();
      const std::string actionName = g_session.GetBodyActionResourceName(baseJob, this->sex, costumeJob, 0);
      CActRes* action = static_cast<CActRes*>(ResourceMgr::Instance().Load(actionName));
      if (!action) {
        return;
      }

      const ActionFrame* actionFrame = &action->Frame(0, 0);
      if (actionFrame && !actionFrame->anchors.empty() && !baseFrame->anchors.empty()) {
        this->extentLeft = static_cast<float>(actionFrame->anchors[0].x - baseFrame->anchors[0].x + cell->x);
        this->extentTop = static_cast<float>(actionFrame->anchors[0].y - baseFrame->anchors[0].y + cell->y);
      }
    }

    void LoadEquipSprite(int slot, const char* name) {
      if (this->equipSprites[slot]) {
        this->equipSprites[slot]->Unlock();
      }

      this->equipSprites[slot] = static_cast<CSprRes*>(ResourceMgr::Instance().Load(name));

      if (this->equipSprites[slot]) {
        this->equipSprites[slot]->Lock();
      }
    }
  };
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  g_host = host;
  constexpr const char* name = "NoGMSprite";
  return host->Replace(ro::Address(&CPc::LoadEquipAction), ro::Address(&PcNoGMSprite::LoadEquipAction), name) &&
         host->Replace(ro::Address(&CPc::LoadEquipSprite), ro::Address(&PcNoGMSprite::LoadEquipSprite), name);
}

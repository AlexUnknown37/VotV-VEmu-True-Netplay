// Shared ImGui renderer for the "Game consoles" section (used by Folder Sync in paired mode, and by
// VotV True Netplay or VEmu MP Video Streaming in standalone mode). Pure header-only UI over plain-C
// emu_host_api::UiState so ImGui never crosses a DLL boundary.
#pragma once
#include "folder_sync/emu_host_api.h"
#include "imgui.h"
#include <functional>
#include <string>

namespace emu_host_api {
inline const char* SlotWho(int slot) {
    static const char* names[] = {"The host", "Guest 1", "Guest 2", "Guest 3"};
    return names[slot & 3];
}

inline void DrawConsolesUi(const UiState& s, const std::string& seatKeyName, int padChoice, bool pairedWithFolderSync,
                           const std::function<void(UiAction, int)>& act) {
    if (s.duplicateVideoMod) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.85f, 0.25f, 1.0f));
        ImGui::TextWrapped("Warning: VEmu MP Video Streaming was skipped because VotV True Netplay already includes VEmu video streaming. You can disable or remove VEmu MP Video Streaming.");
        ImGui::PopStyleColor();
    }
    if (!s.any) {
        if (!pairedWithFolderSync) ImGui::TextWrapped("No VEmu console is running a game yet. Start a game on a VEmu console bound to a TV, or walk up to another player's TV.");
        return;
    }
    ImGui::SeparatorText("Game consoles");
    if (s.layoutBad) ImGui::TextWrapped("This game build is not VotV 0.9.0n, so game pictures cannot be sent or shown.");
    if (s.noCodec) {
        const char* dirName = pairedWithFolderSync ? "Folder Sync" : (s.videoOnly ? "VEmuVideoStream" : "VEmuNetplay");
        ImGui::TextWrapped("This computer cannot make or show game pictures yet: its Windows has no video codec "
            "(a Steam Deck, Linux and Windows N are like that). Get openh264-2.7.0-win64.dll from Cisco (ciscobinary.openh264.org) "
            "and put it in the %s folder, next to keys.json.", dirName);
    }
    if (s.usedOpenH264) ImGui::TextUnformatted("OpenH264 Video Codec provided by Cisco Systems, Inc.");
    if (s.mineOn) {
        if (s.mineNeed) ImGui::TextWrapped("Your console is on. Other players are watching it (%d pictures/s, %d kbit/s).", s.sentPictures, s.sentKbit);
        else ImGui::TextUnformatted("Your console is on. Nobody is watching it right now.");
        bool join = s.mineJoin != 0;
        if (ImGui::Checkbox("Let other players join my game as player 2 to 4", &join)) act(UiSetMineJoin, join ? 1 : 0);
        if (!s.videoOnly) {
            bool wanted = s.ownerWanted != 0;
            if (ImGui::Checkbox("True netplay: a player who has this game runs it on their own PC (reloads my game once; it goes on where it was)", &wanted))
                act(UiSetOwnerWanted, wanted ? 1 : 0);
            if (s.ownerLine[0]) ImGui::TextWrapped("%s", s.ownerLine);
        } else {
            ImGui::TextDisabled("Video streaming mode (live H.264/Opus + P2-P4). For 60 fps local execution, use VotV True Netplay instead.");
        }
        for (int i = 0; i < 3; ++i) if (s.seats[i] >= 0) ImGui::Text("Player %d in the game: %s", i + 2, SlotWho(s.seats[i]));
    }
    for (int i = 0; i < 4; ++i) {
        const auto& p = s.peers[i];
        if (!p.active) continue;
        ImGui::PushID(i);
        if (!p.subscribed) {
            if (!p.hasTv) ImGui::Text("%s has a console on (no TV connected).", SlotWho(i));
            else if (p.missingTv) ImGui::TextWrapped("%s has a console on, but its TV is not in your world (for example, a SmartTV+ phone or projector that Multivoid does not sync).", SlotWho(i));
            else ImGui::Text("%s has a console on. Walk up to its TV to watch.", SlotWho(i));
        } else {
            ImGui::Text("%s has a console on. You are watching it (%d pictures/s).", SlotWho(i), p.gotPictures);
            if (p.port) {
                ImGui::Text("You play as player %d.", p.port + 1);
                if (ImGui::Button(("Stop playing (" + seatKeyName + ")###seat").c_str())) act(UiSetSeatAsk, -1);
            } else if (p.join) {
                if (ImGui::Button(("Join as a player (" + seatKeyName + ")###seat").c_str())) act(UiSetSeatAsk, 1);
            } else ImGui::TextUnformatted("Its owner has not opened it for other players.");
            if (p.port && p.controlsFrom[0]) {
                ImGui::TextWrapped("Your controls: %s; %s. Change them in the Keys part of this menu (gamepad) and in VEmu (buttons).", p.controlsFrom,
                    padChoice < 0 ? "keyboard only" : p.padInUse >= 0 ? ("gamepad " + std::to_string(p.padInUse + 1)).c_str() : "no gamepad found, keyboard");
            } else if (p.join) {
                ImGui::TextWrapped("You play with the controls you set in VEmu for %s (else the usual keys: arrows, Z X A S, Q W, Enter, Right Shift); a gamepad works too.",
                    p.system[0] ? p.system : "this console");
            }
            if (p.netOffered) {
                if (s.videoOnly) {
                    ImGui::TextDisabled("Its owner offers true netplay (local execution); you are watching and playing via live video.");
                } else {
                    bool local = p.useLocal != 0;
                    if (ImGui::Checkbox("Run the game on my own PC when I play along (true netplay; needs the same game file)", &local))
                        act(UiSetUseLocal, local ? 1 : 0);
                    if (local) {
                        bool force = p.ignoreChecks != 0;
                        if (ImGui::Checkbox("Force join: ignore file checks (Advanced User - may desync)", &force))
                            act(UiSetIgnoreChecks, force ? 1 : 0);
                        if (force) ImGui::TextDisabled("Skips core, BIOS, and ROM hash checks (matches ROM by filename/stem if needed).");
                    }
                    if (p.guestLine[0]) ImGui::TextWrapped("%s", p.guestLine);
                    if (!pairedWithFolderSync) ImGui::TextDisabled("Standalone mode: install VotV Folder Sync for automatic ROM/BIOS/core sync prompts.");
                }
            }
        }
        ImGui::PopID();
    }
}
}

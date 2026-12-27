// Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
// ============================================================================
//  anim.hpp -- public surface of the anim-replication engine, plus the two
//  entry points the loader/menu wiring calls:
//
//    NetPatch()      called by the loader BEFORE the game runs
//                    (defined in net-patches.cpp)
//    NetTick()       called every frame on the game thread
//                    (defined in match/match.cpp)
// ============================================================================
#pragma once

#include <cstdint>   // uint16_t / uint32_t / uint64_t used in the anim-replication decls below

// Gates all per-frame net work. Set and cleared by coop.cpp: "the co-op hooks are
// installed and wanted", not "a session runs".
extern bool multiplayer;

void NetTick();

// The anim engine's early frame steps (frame-clock publish, snapshot-node
// service, anim-hook install), defined in anim/anim-hooks.cpp. The driver
// (NetTick, match/match.cpp) calls this FIRST each frame.
void NetAnimTickEarly();
void NetTickPosePlayout();  // after draining network packets, before placing the puppet

// ---- NPC-puppet anim replication -- full AnimCmdList replay ----------------
// SENDER: capture the local player's exact inner AnimCmdList (clip pointers
// rewritten to StringId64 names) + aim spine into the outgoing state.
// RECEIVER: replay that command list onto the remote NPC inside its own
// CreateAnimCmds (resolving names -> local anims, re-deriving feather masks).
// Aim is copied post-anim either way. Install() wires both engine hooks once.
//   spine20 = float[20]. There is no base-clip fallback: animate_ would start a real
// anim state whose baked root motion drags the puppet against the replicated locator.
// The AnimCmdList itself rides in its own packet (see NetGet/NetSetRemoteAnimCmds).
void NetCaptureLocalAnim(float* spine20);

// ---- co-op enemy animation copies ------------------------------------------------------------
// SENDER: capture ONE enemy's AnimCmdList on a second channel, alongside the player's (0 = off).
// NetGetEnemyAnimCmdsRaw packs its newest list raw (no dictionary: any receiver slot can decode
// it); NetGetObjectSpine reads any character's spine quats. GAME THREAD.
uint32_t NetAnimClockMs();   // (see below)
uint32_t NetFrameClockMs();  // game thread: the engine's own frame time, for poses (what this frame shows, not when our tick ran)
// Diagnostics: one replay slot's frames since the last call -- replayed, replay failed, torn copy
// (held last good), held last good, released to native anims.
void NetTakeReplayStats(int slot, long* ok, long* fail, long* torn, long* hold, long* native);
// this slot's copy replayed a list within windowMs (so it plays the partner's clip sounds itself). Any thread.
bool NetSlotReplayedRecently(int slot, long windowMs = 500);
void NetGetMoveStats(int slot, long* caught, long* missed);   // anim frames whose object the heap had moved (slot -1 = our player)
void NetClearSlotReplayed(int slot);   // on detach / peer drop
void NetTakeClipStats(int slot, long* ok, long* miss, long* featherEmpty, uint64_t* ids8);
void     NetSetEnemyCaptureSource(uint64_t objSid);
uint16_t NetGetEnemyAnimCmdsRaw(uint8_t* out, uint16_t maxBytes, uint32_t* outSkelId);
bool     NetGetObjectSpine(uint64_t objSid, float* spine20);
// Partner poses : joint-NAME mapped, so a pose streams between different characters (Abby -> Lev).
//   Sender: NetTickPoseSelection (game thread, every frame) keeps the table of which of the local rig's joints go on
//   the wire; NetGetPoseSelection reads it for the CoopPoseMap packet; NetGetLocalPose is the latest finished pose
//   (mapped = q[i] is selection joint i).
//   Receiver: NetSetRemotePoseMap stores the sender's joint names, NetTickPoseMapFor (game thread, every frame, per
//   puppet; touches the puppet only while npcSid exists and still owns the slot's AnimControl) builds each puppet's
//   name -> joint map, NetSetRemotePose queues a pose; hk_PostAnim writes it onto the puppet.
void     NetTickPoseSelection();
bool     NetGetPoseSelection(uint32_t* skelId, uint16_t* count, uint16_t* t0Pos, uint64_t* sids, uint32_t* version, float* bindRootY);
bool     NetGetLocalPose(int* count, float* t0, float (*q)[4], uint32_t* skelId, bool* mapped);   // game thread: the local player's latest finished pose
void     NetSetRemotePoseMap(int slot, uint32_t skelId, int count, int t0Pos, const uint64_t* sids, float bindRootY);   // bindRootY:, 0 = unknown
void     NetTickPoseMapFor(int slot, uint64_t npcSid);
uint32_t NetPartnerRigDiffers();   // nonzero = the partners' pose maps say their rig gate drops our player lists
void     NetSetRemotePose(int slot, int count, const float* t0, const float (*q)[4], uint32_t skelId, uint8_t flags,
                          uint32_t sendMs, const float* rootPos, const float* rootRot);   // game thread: a partner's streamed pose (+ its send time and root, root may be null)
bool     NetGetRemoteRoot(int slot, float* pos, float* rot);   // game thread: the root on the pose play clock, only while that pose drives the copy
bool     NetStepRemoteRoot(int slot, float* frame);   // anim job (the copy's root update): frame = pos[4] + rot[4] as placed by the tick -> where this frame shows it
long     NetTakePoseApplied(int slot);
void     NetSetVictimCaptureObj(uintptr_t obj, uint32_t pid = 0);                     // attacker: capture this object's pose (0 = stop); pid = its ProcessId (survives heap compaction)
bool     NetGetVictimPose(int* count, float* t0, float (*q)[4]);
// what the receiver does with an enemy pose of `count` joints on its copy (game thread, for logging)
void     NetSetRemoteVictimPose(uintptr_t targetAC, uint32_t pid, uintptr_t targetObj, int count, const float* t0, const float (*q)[4]);   // partner: write onto this AnimControl's object (joint-name mapped across rigs)
void     NetClearRemoteVictimPose();
long     NetTakeVictimPoseApplied();
void     NetSetCombatPoseObj(int k, uintptr_t obj, uint32_t pid = 0, bool keepPose = false);   // host: capture this enemy's pose on channel k (0 = stop); a heap move of the same pid keeps the pose
bool     NetGetCombatPose(int k, int* count, float* t0, float (*q)[4]);
void     NetSetRemoteCombatPose(int k, uintptr_t targetAC, uint32_t targetPid, uintptr_t targetObj, int count, const float* t0, const float (*q)[4],
                                float alpha);   // partner: interpolated onto that enemy (joint-name mapped across rigs)
void     NetSetCombatPairAlpha(int k, float alpha);                                       // how far from the pose before to the newest one (0..1), every frame
void     NetFadeRemoteCombatPose(int k);                   // its AI runs here again: the last pose fades out (posemap::kFadeMs)
bool     NetCombatPoseFading(int k);
void     NetClearRemoteCombatPose(int k);
long     NetTakeCombatPoseApplied(int k);                                                // frames a streamed pose was written onto the copy
void     NetTakeCombatPoseSkips(int k, long* out3);                                   // frames not written: stale / torn / rig
void     NetPeekCombatPoseStats(int k, long* applied, long* rigSkips);                // the same counters, NOT reset (null = skip)
// RECEIVER: make a replay slot target an NPC with its OWN rig (the copying enemy's skeleton and
// anim table instead of the local player's). Returns true once the rig is known (its skeleton
// is learned from the NPC's next animation call, so call this every frame until it is).
bool     NetSetSlotOwnRig(int slot, uint64_t npcSid);
void     NetClearSlotOwnRig(int slot);
// PER REMOTE SLOT (0..kMaxNetPlayers-1): each remote puppet has its own replay state, so a 2v2's
// three remotes each animate from their own replicated list. slot = the ORIGINAL author's net slot.
void NetApplyRemoteAnim(int slot, uint64_t npcSid, const float* spine20);
// Publish one puppet's replicated weapon-IK feather fade (0..1). GAME THREAD, once per
// frame per remote, alongside NetApplyRemoteAnim.
//   The puppet cannot work this out for itself. On the PLAYER the engine runs weapon grip
// IK by calling WeaponIKFeather::Apply directly and emits no anim command, so the captured
// list never contains it; on an NPC it comes from the anim-state layer walk, which our
// replay replaces wholesale, so ND's own emitter never runs at all. Without this the
// puppet's arms keep the pose the sender
// had with no correction onto the weapon it is actually holding: the residual
// "holding it wrong" after the attach point itself is correct.
//   0 = weapon stowed -> no arm solve at all (this is also the reset value).
void NetSetPuppetWeaponIk(int slot, float fade);

// Immediately stop ONE puppet's anim replay: clears its drive pointers so the CreateAnimCmds /
// PostAnim hooks no longer recognise (and write into) that puppet's AnimControl. Call this the
// instant a puppet is dead / being killed / respawned -- continuing to replay onto a dying or
// freed NPC's joint stack corrupts memory and crashes.
// dropLastGood=true (the default) also forgets the pose the puppet was holding, so a slot handed
// to a DIFFERENT peer can never replay the previous occupant's pose. Pass false when the puppet
// objects are merely being re-created for the same peer (our own respawn) -- the replicated list
// belongs to the sender's rig, not to our death, and wiping it snaps every remote to bind pose.
void NetClearRemoteAnim(int slot, bool dropLastGood = true);

// Per-slot "the owner is still sending us STATE packets" flag, published ONCE PER FRAME from
// the GAME THREAD (replication::Tick) and read lock-free by the anim thread's release ladder.
// A stalled ANIM stream and a departed PLAYER are different things: the ladder used to treat
// them the same and hand the puppet back to its native anim-state machine, which script mode
// does not stop -- so the NPC resumed idling, looking and aiming. That was invisible while the
// puppet was parked on `zen` (its "native idle" WAS zen); with zen gone it is the visible
// "it reacts once the anim sync stops". Release only when the slot itself is really gone.
void NetSetSlotStreamAlive(int slot, bool alive);

// ---- POSE INTERPOLATION (the smoothing) -----------------------------------------------
// Puppets change pose only when a packet lands, and are frozen in between, while their root
// transform is smoothly lerped - two clocks on one body, which is the visible "snapping".
// With this on, each DISTINCT received pose is translated exactly once into one of two stores
// and every frame merely restores both and blends by a playback clock running 25 ms behind the
// newest sample. Steady state is 14 dwords with no clip lookups - cheaper as well as smoother.
// Requires protocol v29 (AnimCmdPayload::sendMs) on both ends.

// learn this enemy's rig (segment-0 joint names, bind root height) for the
// cross-rig combat / victim pose map. true only when a new segment-0 joint count was added to the table.
bool NetLearnEnemyRig(uintptr_t obj, uint32_t* outSkelId = nullptr, int* outSeg0Anim = nullptr);
// ---- synced backpack take-off (GAME THREAD; guarded reads; engine mesh calls behind an exe 1.6.0 + prologue check) ----
// Hide / show charObj's worn backpack sub-mesh ([obj+0x1B0] MeshComponent): preferredMeshSid (when showing, *inoutTrackedSid
// first), else the first sub-mesh named "*backpack*". *inoutTrackedSid = the hidden sid (0 after showing). false = not found.
bool NetSetCharacterBackpackMeshVisible(uintptr_t charObj, uint64_t preferredMeshSid, bool visible, uint64_t* inoutTrackedSid);
// Hide / show every sub-mesh of obj. Hiding records in *inoutShownBits which of sub-meshes 0..31 were up, and showing with
// non-zero bits brings back only those (never a sub-mesh the look keeps hidden); null / 0 = all.
bool NetSetAllMeshesVisible(uintptr_t obj, bool visible, uint32_t* inoutShownBits = nullptr);
// one sub-mesh of obj by its mesh id. Read: 1 = shown, 0 = hidden, -1 = not on this body, or no sub-mesh is shown at the moment
int NetSubMeshShown(uintptr_t obj, uint64_t meshSid);
void NetSetSubMeshShown(uintptr_t obj, uint64_t meshSid, bool shown);
// which of obj's sub-meshes 0..31 are shown (bit i) and its sub-mesh count. false = no mesh component
bool NetGetMeshShownBits(uintptr_t obj, uint32_t* outBits, int* outCount);
// Our ProcessBackpack: active = off the back. While active: its world locator, skeleton id and own AnimCmd list in wire form
// (outCmds holds kCoopBackpackCmds); the hook captures that list ONLY while active. false = no player / backpack controller.
// outLookSid = the bag's look id (object +0x180, worn or off; 0 = no bag)
bool NetReadLocalBackpack(bool* outActive, uint32_t* outSkelId, float outPos[3], float outRot[4], uint32_t* outCmds, int* outCmdCount,
                          uint64_t* outLookSid = nullptr);
void NetStopLocalBackpack();              // session over: stop capturing our backpack's list
// obj's AnimControl + skeleton id (0 = none) and sub-mesh count
bool NetGetObjectAnimInfo(uintptr_t obj, uintptr_t* outAC, uint32_t* outSkelId, int* outMeshCount);
// The prop standing in for partner slot's backpack replays this list (hk_CreateAnimCmds; fresh < 1.5 s, same skeleton,
// every clip resolved -- else the engine's own list for it). Clear = stop.
void NetSetRemoteBackpackAnim(int slot, uintptr_t bpAC, uint32_t skelId, const uint32_t* cmds, int cmdCount);
void NetClearRemoteBackpackAnim(int slot);
bool NetHasBackpackReplayed(int slot);   // any frame replayed since the last NetForgetBackpackReplay
void NetForgetBackpackReplay(int slot);
uintptr_t NetLocalBackpackObj();                         // our ProcessBackpack (last NetReadLocalBackpack), 0 = none
void NetSetRemoteBackpackFg(int slot, uintptr_t fg);
// keep the shown remote backpack prop animated. GAME THREAD. Marks the prop's pid so the PutAnimToSleep hook
// (exe+1AFE050) refuses to sleep it, then wakes it with the engine's ResumeAnim (exe+1AFF310) if it is asleep /
// suspended. NetClearRemoteBackpackAnim releases it (a hidden prop sleeps normally again).
void NetKeepRemoteBackpackAwake(int slot, uintptr_t prop);
// backpack pose-stream fallback for clips that are not resident on the receiver.
// SENDER: hk_Case5 captures our off-the-back backpack's local pose per anim segment. GAME THREAD: false = no fresh
// (<= 250 ms), untorn capture of seg; else out holds bpSkelId / seg / count / t0 / q (sendMs / seq are the caller's) and
// outLen the bytes to send.
struct CoopBackpackPosePayload;
bool NetReadLocalBackpackPose(int seg, CoopBackpackPosePayload* out, int* outLen);
// RECEIVER (game thread): slot's latest pose of seg. hk_Case5 writes it onto that slot's prop on frames whose list was declined.
void NetSetRemoteBackpackPose(int slot, int seg, uint32_t skelId, int count, const float t0[3], const float (*q)[4]);
// ---- the moving parts of a gun (GAME THREAD) ---- kind: 0 the gun in the hand, 1 the gun on the workbench, 2 the loose parts beside it.
// SENDER: watch obj (0 = none) from now on and give its last list. Returns how many joints stand away from rest, -1 = nothing seen
// of this object yet; more than kGunJoints = too many for a packet, *out is not filled.
struct CoopGunPosePayload;
int NetReadLocalGun(int kind, uintptr_t obj, CoopGunPosePayload* out);
// RECEIVER: a packet (false = damaged), and every tick the object that shows the list of `id` here (0 = none).
bool NetAddRemoteGun(int slot, const uint8_t* data, size_t size);
void NetShowRemoteGun(int slot, int kind, uintptr_t obj, uint64_t id);
void NetNoteRemoteShot(int slot);          // the copy fires: its gun plays its own shot for a moment

// KILL SWITCH for the whole AnimCmdList pipeline (capture hook, replay, packets,
// aim spine copy). Set false to take it completely out of the picture -- the engine
// hooks are not even installed -- so a crash can be attributed to it or ruled out.
// Flipping it back to true at runtime installs the hooks on the next frame.
extern bool g_animSyncEnabled;

// AnimCmdList transfer (net-session owns the packet; the anim engine owns the buffers).
//   NetGetLocalAnimCmds  -- SENDER: copy the latest captured list out. Returns dwords (0 = none).
//   NetAnimRxIngest      -- RECEIVER, step 1: the per-author sequence gate. Called by the
//                          session's HandleAnimCmd BEFORE payload parse/size validation.
//                          Returns false for a reordered/duplicate packet -- the caller must
//                          drop it and, on the host, must NOT relay it (drop-before-relay).
//                          The -1024 restart window and the baseline reset tiers are
//                          documented at the definition (anim-rx.cpp).
//   NetSetRemoteAnimCmds -- RECEIVER, step 2: decode/validate/publish the accepted list to the
//                          puppet replay hook.
// skelId gates replay: the engine soft-fails a rig mismatch to an empty pose, which
// is precisely the input that poisons a one-sided blend, so a differing rig must not
// replay at all. 0 from the getter means "nothing to send this frame".
// The list is BIT-PACKED on the wire (~1424 B raw -> ~250 B, bit-exact -- see the codec
// in anim-codec.cpp). Get returns BITS written; a raw-dword fallback covers any list the
// packer can't express, so the codec can cost size but never a frame.
uint16_t NetGetLocalAnimCmds(uint8_t* out, uint16_t maxBytes,
    uint32_t* outSkelId, uint8_t* outEpoch);
bool     NetAnimRxIngest(int authorSlot, uint32_t seq);
void     NetSetRemoteAnimCmds(int senderSlot, const uint8_t* data, uint16_t bits, uint32_t skelId, uint8_t epoch,
    uint32_t sendMs);   // sendMs: author's capture time (v29), the interp time base
// FULL reset -- TX re-define + wipe EVERY sender's rx dictionary + replay banks + the rx
// sequence baselines. Use ONLY on full session teardown (LeaveInternal). For incremental
// events use NetAnimTxReset / NetAnimClearSlot below, which never wipe a co-present
// converged sender's learned dict.
void     NetAnimDictReset();
// Clear the per-session anim residuals no reset tier owns: the per-slot effect phase caches
// (AnimReplay fields, applied on the anim thread via the deferred-clear protocol) and the
// local skeleton pointer (g_localSkel: stale across level loads). Called from session
// teardown at the same point NetAnimDictReset runs.
void     NetAnimResetSessionResiduals();
// TX-only re-definition for incremental lifecycle events (peer joins, roster grows, keepalive
// re-Hello): re-defines our own clips to all receivers via an epoch bump; touches no rx dict.
void     NetAnimTxReset();
// Clear one sender's replay bank + learned rx dictionary + rx sequence baseline (peer
// dropped / that slot restarted).
void     NetAnimClearSlot(int slot);
void NetPuppetAnimInstall();

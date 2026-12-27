; Modified for Psychies No Return Co-op by Psych since 2 December 2026. GPL-3.0; terms: NOTICE and, for Psych's changes, NOTICE-PSYCHIES.
; Offsets correspond to winmm_names.inc. Keep the shared lazy path when regenerating.
EXTERN g_to1WinmmFns:QWORD
EXTERN To1ResolveWinmm:PROC

.code

DispatchWinmm PROC
    lea rax, g_to1WinmmFns
    mov rax, QWORD PTR [rax + r11]
    test rax, rax
    jz ResolveWinmm
    jmp rax
DispatchWinmm ENDP

; Preserve the complete Windows x64 argument register set and leave stack arguments
; in place for the tail jump. Reserve 32 bytes of home space for the resolver.
ResolveWinmm PROC FRAME
    sub rsp, 88h
    .allocstack 88h
    .endprolog
    mov [rsp + 20h], rcx
    mov [rsp + 28h], rdx
    mov [rsp + 30h], r8
    mov [rsp + 38h], r9
    movdqu [rsp + 40h], xmm0
    movdqu [rsp + 50h], xmm1
    movdqu [rsp + 60h], xmm2
    movdqu [rsp + 70h], xmm3
    mov ecx, r11d
    call To1ResolveWinmm
    mov rcx, [rsp + 20h]
    mov rdx, [rsp + 28h]
    mov r8, [rsp + 30h]
    mov r9, [rsp + 38h]
    movdqu xmm0, [rsp + 40h]
    movdqu xmm1, [rsp + 50h]
    movdqu xmm2, [rsp + 60h]
    movdqu xmm3, [rsp + 70h]
    add rsp, 88h
    jmp rax
ResolveWinmm ENDP

CloseDriver PROC
    mov r11d, 0
    jmp DispatchWinmm
CloseDriver ENDP

DefDriverProc PROC
    mov r11d, 8
    jmp DispatchWinmm
DefDriverProc ENDP

DriverCallback PROC
    mov r11d, 16
    jmp DispatchWinmm
DriverCallback ENDP

DrvGetModuleHandle PROC
    mov r11d, 24
    jmp DispatchWinmm
DrvGetModuleHandle ENDP

GetDriverModuleHandle PROC
    mov r11d, 32
    jmp DispatchWinmm
GetDriverModuleHandle ENDP

OpenDriver PROC
    mov r11d, 40
    jmp DispatchWinmm
OpenDriver ENDP

PlaySound PROC
    mov r11d, 48
    jmp DispatchWinmm
PlaySound ENDP

PlaySoundA PROC
    mov r11d, 56
    jmp DispatchWinmm
PlaySoundA ENDP

PlaySoundW PROC
    mov r11d, 64
    jmp DispatchWinmm
PlaySoundW ENDP

SendDriverMessage PROC
    mov r11d, 72
    jmp DispatchWinmm
SendDriverMessage ENDP

WOWAppExit PROC
    mov r11d, 80
    jmp DispatchWinmm
WOWAppExit ENDP

auxGetDevCapsA PROC
    mov r11d, 88
    jmp DispatchWinmm
auxGetDevCapsA ENDP

auxGetDevCapsW PROC
    mov r11d, 96
    jmp DispatchWinmm
auxGetDevCapsW ENDP

auxGetNumDevs PROC
    mov r11d, 104
    jmp DispatchWinmm
auxGetNumDevs ENDP

auxGetVolume PROC
    mov r11d, 112
    jmp DispatchWinmm
auxGetVolume ENDP

auxOutMessage PROC
    mov r11d, 120
    jmp DispatchWinmm
auxOutMessage ENDP

auxSetVolume PROC
    mov r11d, 128
    jmp DispatchWinmm
auxSetVolume ENDP

joyConfigChanged PROC
    mov r11d, 136
    jmp DispatchWinmm
joyConfigChanged ENDP

joyGetDevCapsA PROC
    mov r11d, 144
    jmp DispatchWinmm
joyGetDevCapsA ENDP

joyGetDevCapsW PROC
    mov r11d, 152
    jmp DispatchWinmm
joyGetDevCapsW ENDP

joyGetNumDevs PROC
    mov r11d, 160
    jmp DispatchWinmm
joyGetNumDevs ENDP

joyGetPos PROC
    mov r11d, 168
    jmp DispatchWinmm
joyGetPos ENDP

joyGetPosEx PROC
    mov r11d, 176
    jmp DispatchWinmm
joyGetPosEx ENDP

joyGetThreshold PROC
    mov r11d, 184
    jmp DispatchWinmm
joyGetThreshold ENDP

joyReleaseCapture PROC
    mov r11d, 192
    jmp DispatchWinmm
joyReleaseCapture ENDP

joySetCapture PROC
    mov r11d, 200
    jmp DispatchWinmm
joySetCapture ENDP

joySetThreshold PROC
    mov r11d, 208
    jmp DispatchWinmm
joySetThreshold ENDP

mciDriverNotify PROC
    mov r11d, 216
    jmp DispatchWinmm
mciDriverNotify ENDP

mciDriverYield PROC
    mov r11d, 224
    jmp DispatchWinmm
mciDriverYield ENDP

mciExecute PROC
    mov r11d, 232
    jmp DispatchWinmm
mciExecute ENDP

mciFreeCommandResource PROC
    mov r11d, 240
    jmp DispatchWinmm
mciFreeCommandResource ENDP

mciGetCreatorTask PROC
    mov r11d, 248
    jmp DispatchWinmm
mciGetCreatorTask ENDP

mciGetDeviceIDA PROC
    mov r11d, 256
    jmp DispatchWinmm
mciGetDeviceIDA ENDP

mciGetDeviceIDFromElementIDA PROC
    mov r11d, 264
    jmp DispatchWinmm
mciGetDeviceIDFromElementIDA ENDP

mciGetDeviceIDFromElementIDW PROC
    mov r11d, 272
    jmp DispatchWinmm
mciGetDeviceIDFromElementIDW ENDP

mciGetDeviceIDW PROC
    mov r11d, 280
    jmp DispatchWinmm
mciGetDeviceIDW ENDP

mciGetDriverData PROC
    mov r11d, 288
    jmp DispatchWinmm
mciGetDriverData ENDP

mciGetErrorStringA PROC
    mov r11d, 296
    jmp DispatchWinmm
mciGetErrorStringA ENDP

mciGetErrorStringW PROC
    mov r11d, 304
    jmp DispatchWinmm
mciGetErrorStringW ENDP

mciGetYieldProc PROC
    mov r11d, 312
    jmp DispatchWinmm
mciGetYieldProc ENDP

mciLoadCommandResource PROC
    mov r11d, 320
    jmp DispatchWinmm
mciLoadCommandResource ENDP

mciSendCommandA PROC
    mov r11d, 328
    jmp DispatchWinmm
mciSendCommandA ENDP

mciSendCommandW PROC
    mov r11d, 336
    jmp DispatchWinmm
mciSendCommandW ENDP

mciSendStringA PROC
    mov r11d, 344
    jmp DispatchWinmm
mciSendStringA ENDP

mciSendStringW PROC
    mov r11d, 352
    jmp DispatchWinmm
mciSendStringW ENDP

mciSetDriverData PROC
    mov r11d, 360
    jmp DispatchWinmm
mciSetDriverData ENDP

mciSetYieldProc PROC
    mov r11d, 368
    jmp DispatchWinmm
mciSetYieldProc ENDP

midiConnect PROC
    mov r11d, 376
    jmp DispatchWinmm
midiConnect ENDP

midiDisconnect PROC
    mov r11d, 384
    jmp DispatchWinmm
midiDisconnect ENDP

midiInAddBuffer PROC
    mov r11d, 392
    jmp DispatchWinmm
midiInAddBuffer ENDP

midiInClose PROC
    mov r11d, 400
    jmp DispatchWinmm
midiInClose ENDP

midiInGetDevCapsA PROC
    mov r11d, 408
    jmp DispatchWinmm
midiInGetDevCapsA ENDP

midiInGetDevCapsW PROC
    mov r11d, 416
    jmp DispatchWinmm
midiInGetDevCapsW ENDP

midiInGetErrorTextA PROC
    mov r11d, 424
    jmp DispatchWinmm
midiInGetErrorTextA ENDP

midiInGetErrorTextW PROC
    mov r11d, 432
    jmp DispatchWinmm
midiInGetErrorTextW ENDP

midiInGetID PROC
    mov r11d, 440
    jmp DispatchWinmm
midiInGetID ENDP

midiInGetNumDevs PROC
    mov r11d, 448
    jmp DispatchWinmm
midiInGetNumDevs ENDP

midiInMessage PROC
    mov r11d, 456
    jmp DispatchWinmm
midiInMessage ENDP

midiInOpen PROC
    mov r11d, 464
    jmp DispatchWinmm
midiInOpen ENDP

midiInPrepareHeader PROC
    mov r11d, 472
    jmp DispatchWinmm
midiInPrepareHeader ENDP

midiInReset PROC
    mov r11d, 480
    jmp DispatchWinmm
midiInReset ENDP

midiInStart PROC
    mov r11d, 488
    jmp DispatchWinmm
midiInStart ENDP

midiInStop PROC
    mov r11d, 496
    jmp DispatchWinmm
midiInStop ENDP

midiInUnprepareHeader PROC
    mov r11d, 504
    jmp DispatchWinmm
midiInUnprepareHeader ENDP

midiOutCacheDrumPatches PROC
    mov r11d, 512
    jmp DispatchWinmm
midiOutCacheDrumPatches ENDP

midiOutCachePatches PROC
    mov r11d, 520
    jmp DispatchWinmm
midiOutCachePatches ENDP

midiOutClose PROC
    mov r11d, 528
    jmp DispatchWinmm
midiOutClose ENDP

midiOutGetDevCapsA PROC
    mov r11d, 536
    jmp DispatchWinmm
midiOutGetDevCapsA ENDP

midiOutGetDevCapsW PROC
    mov r11d, 544
    jmp DispatchWinmm
midiOutGetDevCapsW ENDP

midiOutGetErrorTextA PROC
    mov r11d, 552
    jmp DispatchWinmm
midiOutGetErrorTextA ENDP

midiOutGetErrorTextW PROC
    mov r11d, 560
    jmp DispatchWinmm
midiOutGetErrorTextW ENDP

midiOutGetID PROC
    mov r11d, 568
    jmp DispatchWinmm
midiOutGetID ENDP

midiOutGetNumDevs PROC
    mov r11d, 576
    jmp DispatchWinmm
midiOutGetNumDevs ENDP

midiOutGetVolume PROC
    mov r11d, 584
    jmp DispatchWinmm
midiOutGetVolume ENDP

midiOutLongMsg PROC
    mov r11d, 592
    jmp DispatchWinmm
midiOutLongMsg ENDP

midiOutMessage PROC
    mov r11d, 600
    jmp DispatchWinmm
midiOutMessage ENDP

midiOutOpen PROC
    mov r11d, 608
    jmp DispatchWinmm
midiOutOpen ENDP

midiOutPrepareHeader PROC
    mov r11d, 616
    jmp DispatchWinmm
midiOutPrepareHeader ENDP

midiOutReset PROC
    mov r11d, 624
    jmp DispatchWinmm
midiOutReset ENDP

midiOutSetVolume PROC
    mov r11d, 632
    jmp DispatchWinmm
midiOutSetVolume ENDP

midiOutShortMsg PROC
    mov r11d, 640
    jmp DispatchWinmm
midiOutShortMsg ENDP

midiOutUnprepareHeader PROC
    mov r11d, 648
    jmp DispatchWinmm
midiOutUnprepareHeader ENDP

midiStreamClose PROC
    mov r11d, 656
    jmp DispatchWinmm
midiStreamClose ENDP

midiStreamOpen PROC
    mov r11d, 664
    jmp DispatchWinmm
midiStreamOpen ENDP

midiStreamOut PROC
    mov r11d, 672
    jmp DispatchWinmm
midiStreamOut ENDP

midiStreamPause PROC
    mov r11d, 680
    jmp DispatchWinmm
midiStreamPause ENDP

midiStreamPosition PROC
    mov r11d, 688
    jmp DispatchWinmm
midiStreamPosition ENDP

midiStreamProperty PROC
    mov r11d, 696
    jmp DispatchWinmm
midiStreamProperty ENDP

midiStreamRestart PROC
    mov r11d, 704
    jmp DispatchWinmm
midiStreamRestart ENDP

midiStreamStop PROC
    mov r11d, 712
    jmp DispatchWinmm
midiStreamStop ENDP

mixerClose PROC
    mov r11d, 720
    jmp DispatchWinmm
mixerClose ENDP

mixerGetControlDetailsA PROC
    mov r11d, 728
    jmp DispatchWinmm
mixerGetControlDetailsA ENDP

mixerGetControlDetailsW PROC
    mov r11d, 736
    jmp DispatchWinmm
mixerGetControlDetailsW ENDP

mixerGetDevCapsA PROC
    mov r11d, 744
    jmp DispatchWinmm
mixerGetDevCapsA ENDP

mixerGetDevCapsW PROC
    mov r11d, 752
    jmp DispatchWinmm
mixerGetDevCapsW ENDP

mixerGetID PROC
    mov r11d, 760
    jmp DispatchWinmm
mixerGetID ENDP

mixerGetLineControlsA PROC
    mov r11d, 768
    jmp DispatchWinmm
mixerGetLineControlsA ENDP

mixerGetLineControlsW PROC
    mov r11d, 776
    jmp DispatchWinmm
mixerGetLineControlsW ENDP

mixerGetLineInfoA PROC
    mov r11d, 784
    jmp DispatchWinmm
mixerGetLineInfoA ENDP

mixerGetLineInfoW PROC
    mov r11d, 792
    jmp DispatchWinmm
mixerGetLineInfoW ENDP

mixerGetNumDevs PROC
    mov r11d, 800
    jmp DispatchWinmm
mixerGetNumDevs ENDP

mixerMessage PROC
    mov r11d, 808
    jmp DispatchWinmm
mixerMessage ENDP

mixerOpen PROC
    mov r11d, 816
    jmp DispatchWinmm
mixerOpen ENDP

mixerSetControlDetails PROC
    mov r11d, 824
    jmp DispatchWinmm
mixerSetControlDetails ENDP

mmDrvInstall PROC
    mov r11d, 832
    jmp DispatchWinmm
mmDrvInstall ENDP

mmGetCurrentTask PROC
    mov r11d, 840
    jmp DispatchWinmm
mmGetCurrentTask ENDP

mmTaskBlock PROC
    mov r11d, 848
    jmp DispatchWinmm
mmTaskBlock ENDP

mmTaskCreate PROC
    mov r11d, 856
    jmp DispatchWinmm
mmTaskCreate ENDP

mmTaskSignal PROC
    mov r11d, 864
    jmp DispatchWinmm
mmTaskSignal ENDP

mmTaskYield PROC
    mov r11d, 872
    jmp DispatchWinmm
mmTaskYield ENDP

mmioAdvance PROC
    mov r11d, 880
    jmp DispatchWinmm
mmioAdvance ENDP

mmioAscend PROC
    mov r11d, 888
    jmp DispatchWinmm
mmioAscend ENDP

mmioClose PROC
    mov r11d, 896
    jmp DispatchWinmm
mmioClose ENDP

mmioCreateChunk PROC
    mov r11d, 904
    jmp DispatchWinmm
mmioCreateChunk ENDP

mmioDescend PROC
    mov r11d, 912
    jmp DispatchWinmm
mmioDescend ENDP

mmioFlush PROC
    mov r11d, 920
    jmp DispatchWinmm
mmioFlush ENDP

mmioGetInfo PROC
    mov r11d, 928
    jmp DispatchWinmm
mmioGetInfo ENDP

mmioInstallIOProcA PROC
    mov r11d, 936
    jmp DispatchWinmm
mmioInstallIOProcA ENDP

mmioInstallIOProcW PROC
    mov r11d, 944
    jmp DispatchWinmm
mmioInstallIOProcW ENDP

mmioOpenA PROC
    mov r11d, 952
    jmp DispatchWinmm
mmioOpenA ENDP

mmioOpenW PROC
    mov r11d, 960
    jmp DispatchWinmm
mmioOpenW ENDP

mmioRead PROC
    mov r11d, 968
    jmp DispatchWinmm
mmioRead ENDP

mmioRenameA PROC
    mov r11d, 976
    jmp DispatchWinmm
mmioRenameA ENDP

mmioRenameW PROC
    mov r11d, 984
    jmp DispatchWinmm
mmioRenameW ENDP

mmioSeek PROC
    mov r11d, 992
    jmp DispatchWinmm
mmioSeek ENDP

mmioSendMessage PROC
    mov r11d, 1000
    jmp DispatchWinmm
mmioSendMessage ENDP

mmioSetBuffer PROC
    mov r11d, 1008
    jmp DispatchWinmm
mmioSetBuffer ENDP

mmioSetInfo PROC
    mov r11d, 1016
    jmp DispatchWinmm
mmioSetInfo ENDP

mmioStringToFOURCCA PROC
    mov r11d, 1024
    jmp DispatchWinmm
mmioStringToFOURCCA ENDP

mmioStringToFOURCCW PROC
    mov r11d, 1032
    jmp DispatchWinmm
mmioStringToFOURCCW ENDP

mmioWrite PROC
    mov r11d, 1040
    jmp DispatchWinmm
mmioWrite ENDP

mmsystemGetVersion PROC
    mov r11d, 1048
    jmp DispatchWinmm
mmsystemGetVersion ENDP

sndPlaySoundA PROC
    mov r11d, 1056
    jmp DispatchWinmm
sndPlaySoundA ENDP

sndPlaySoundW PROC
    mov r11d, 1064
    jmp DispatchWinmm
sndPlaySoundW ENDP

timeBeginPeriod PROC
    mov r11d, 1072
    jmp DispatchWinmm
timeBeginPeriod ENDP

timeEndPeriod PROC
    mov r11d, 1080
    jmp DispatchWinmm
timeEndPeriod ENDP

timeGetDevCaps PROC
    mov r11d, 1088
    jmp DispatchWinmm
timeGetDevCaps ENDP

timeGetSystemTime PROC
    mov r11d, 1096
    jmp DispatchWinmm
timeGetSystemTime ENDP

timeGetTime PROC
    mov r11d, 1104
    jmp DispatchWinmm
timeGetTime ENDP

timeKillEvent PROC
    mov r11d, 1112
    jmp DispatchWinmm
timeKillEvent ENDP

timeSetEvent PROC
    mov r11d, 1120
    jmp DispatchWinmm
timeSetEvent ENDP

waveInAddBuffer PROC
    mov r11d, 1128
    jmp DispatchWinmm
waveInAddBuffer ENDP

waveInClose PROC
    mov r11d, 1136
    jmp DispatchWinmm
waveInClose ENDP

waveInGetDevCapsA PROC
    mov r11d, 1144
    jmp DispatchWinmm
waveInGetDevCapsA ENDP

waveInGetDevCapsW PROC
    mov r11d, 1152
    jmp DispatchWinmm
waveInGetDevCapsW ENDP

waveInGetErrorTextA PROC
    mov r11d, 1160
    jmp DispatchWinmm
waveInGetErrorTextA ENDP

waveInGetErrorTextW PROC
    mov r11d, 1168
    jmp DispatchWinmm
waveInGetErrorTextW ENDP

waveInGetID PROC
    mov r11d, 1176
    jmp DispatchWinmm
waveInGetID ENDP

waveInGetNumDevs PROC
    mov r11d, 1184
    jmp DispatchWinmm
waveInGetNumDevs ENDP

waveInGetPosition PROC
    mov r11d, 1192
    jmp DispatchWinmm
waveInGetPosition ENDP

waveInMessage PROC
    mov r11d, 1200
    jmp DispatchWinmm
waveInMessage ENDP

waveInOpen PROC
    mov r11d, 1208
    jmp DispatchWinmm
waveInOpen ENDP

waveInPrepareHeader PROC
    mov r11d, 1216
    jmp DispatchWinmm
waveInPrepareHeader ENDP

waveInReset PROC
    mov r11d, 1224
    jmp DispatchWinmm
waveInReset ENDP

waveInStart PROC
    mov r11d, 1232
    jmp DispatchWinmm
waveInStart ENDP

waveInStop PROC
    mov r11d, 1240
    jmp DispatchWinmm
waveInStop ENDP

waveInUnprepareHeader PROC
    mov r11d, 1248
    jmp DispatchWinmm
waveInUnprepareHeader ENDP

waveOutBreakLoop PROC
    mov r11d, 1256
    jmp DispatchWinmm
waveOutBreakLoop ENDP

waveOutClose PROC
    mov r11d, 1264
    jmp DispatchWinmm
waveOutClose ENDP

waveOutGetDevCapsA PROC
    mov r11d, 1272
    jmp DispatchWinmm
waveOutGetDevCapsA ENDP

waveOutGetDevCapsW PROC
    mov r11d, 1280
    jmp DispatchWinmm
waveOutGetDevCapsW ENDP

waveOutGetErrorTextA PROC
    mov r11d, 1288
    jmp DispatchWinmm
waveOutGetErrorTextA ENDP

waveOutGetErrorTextW PROC
    mov r11d, 1296
    jmp DispatchWinmm
waveOutGetErrorTextW ENDP

waveOutGetID PROC
    mov r11d, 1304
    jmp DispatchWinmm
waveOutGetID ENDP

waveOutGetNumDevs PROC
    mov r11d, 1312
    jmp DispatchWinmm
waveOutGetNumDevs ENDP

waveOutGetPitch PROC
    mov r11d, 1320
    jmp DispatchWinmm
waveOutGetPitch ENDP

waveOutGetPlaybackRate PROC
    mov r11d, 1328
    jmp DispatchWinmm
waveOutGetPlaybackRate ENDP

waveOutGetPosition PROC
    mov r11d, 1336
    jmp DispatchWinmm
waveOutGetPosition ENDP

waveOutGetVolume PROC
    mov r11d, 1344
    jmp DispatchWinmm
waveOutGetVolume ENDP

waveOutMessage PROC
    mov r11d, 1352
    jmp DispatchWinmm
waveOutMessage ENDP

waveOutOpen PROC
    mov r11d, 1360
    jmp DispatchWinmm
waveOutOpen ENDP

waveOutPause PROC
    mov r11d, 1368
    jmp DispatchWinmm
waveOutPause ENDP

waveOutPrepareHeader PROC
    mov r11d, 1376
    jmp DispatchWinmm
waveOutPrepareHeader ENDP

waveOutReset PROC
    mov r11d, 1384
    jmp DispatchWinmm
waveOutReset ENDP

waveOutRestart PROC
    mov r11d, 1392
    jmp DispatchWinmm
waveOutRestart ENDP

waveOutSetPitch PROC
    mov r11d, 1400
    jmp DispatchWinmm
waveOutSetPitch ENDP

waveOutSetPlaybackRate PROC
    mov r11d, 1408
    jmp DispatchWinmm
waveOutSetPlaybackRate ENDP

waveOutSetVolume PROC
    mov r11d, 1416
    jmp DispatchWinmm
waveOutSetVolume ENDP

waveOutUnprepareHeader PROC
    mov r11d, 1424
    jmp DispatchWinmm
waveOutUnprepareHeader ENDP

waveOutWrite PROC
    mov r11d, 1432
    jmp DispatchWinmm
waveOutWrite ENDP

END

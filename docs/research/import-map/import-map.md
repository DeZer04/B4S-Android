# B4S-Android: static import map

Game: `F:\PS4\CUSA01159\uroot` · eboot needs modules: `libSceAppContent.prx`, `libSceAppContentUtil`, `libSceAudioOut`, `libSceAudioOut.prx`, `libSceAvPlayer`, `libSceAvPlayer.prx`, `libSceCommonDialog`, `libSceCommonDialog.prx`, `libSceErrorDialog`, `libSceErrorDialog.prx`, `libSceFiber`, `libSceFiber.prx`, `libSceGameLiveStreaming`, `libSceGameLiveStreaming.prx`, `libSceGnmDriver`, `libSceGnmDriver_padebug.prx`, `libSceHttp`, `libSceHttp.prx`, `libSceIme`, `libSceIme.prx`, `libSceImeDialog`, `libSceImeDialog.prx`, `libSceInvitationDialog`, `libSceInvitationDialog.prx`, `libSceMouse`, `libSceMouse.prx`, `libSceMsgDialog`, `libSceMsgDialog.prx`, `libSceNet`, `libSceNet.prx`, `libSceNetCtl`, `libSceNetCtl.prx`, `libSceNgs2`, `libSceNgs2.prx`, `libSceNpAuth`, `libSceNpAuth.prx`, `libSceNpCommerce`, `libSceNpCommerce.prx`, `libSceNpCommon`, `libSceNpCommon.prx`, `libSceNpManager`, `libSceNpManager.prx`, `libSceNpMatching2`, `libSceNpMatching2.prx`, `libSceNpParty`, `libSceNpParty.prx`, `libSceNpProfileDialog`, `libSceNpProfileDialog.prx`, `libSceNpScore`, `libSceNpScoreRanking.prx`, `libSceNpTrophy`, `libSceNpTrophy.prx`, `libSceNpTus`, `libSceNpTus.prx`, `libSceNpWebApi`, `libSceNpWebApi.prx`, `libScePad`, `libScePad.prx`, `libScePlayGo`, `libScePlayGo.prx`, `libSceRemoteplay`, `libSceRemoteplay.prx`, `libSceRtc`, `libSceRtc.prx`, `libSceSaveData`, `libSceSaveData.prx`, `libSceSaveDataDialog`, `libSceSaveDataDialog.prx`, `libSceScreenShot`, `libSceScreenShot.prx`, `libSceSharePlay`, `libSceSharePlay.prx`, `libSceSsl`, `libSceSsl.prx`, `libSceSysmodule`, `libSceSysmodule.prx`, `libSceSystemService`, `libSceSystemService.prx`, `libSceUserService`, `libSceUserService.prx`, `libSceVideoOut`, `libSceVideoOut.prx`, `libSceVideoRecording`, `libSceVideoRecording.prx`, `libSceVoiceQoS`, `libSceVoiceQoS.prx`, `libSceWebBrowserDialog`, `libSceWebBrowserDialog.prx`, `libc`, `libc.prx`, `libkernel`, `libkernel.prx`

| Shipped module | Imports | Exports | Note |
|---|---|---|---|
| `libc.prx` | 79 | 2140 | linked by the PC port |
| `libSceFace.prx` | 18 | 29 | not linked by the PC port |
| `libSceFaceTracker.prx` | 27 | 21 | not linked by the PC port |
| `libSceFios2.prx` | 81 | 165 | linked by the PC port |
| `libSceHand.prx` | 5 | 5 | not linked by the PC port |
| `libSceHandTracker.prx` | 11 | 4 | not linked by the PC port |
| `libSceHeadTracker.prx` | 40 | 9 | not linked by the PC port |
| `libSceS3DConversion.prx` | 74 | 4 | not linked by the PC port |
| `libSceSmart.prx` | 60 | 48 | not linked by the PC port |

**657 unique imports** (eboot + linked game modules): pc-port-hle 523, game-module 105, missing 29

| Library | Total | game-module | pc-port-hle | firmware | missing |
|---|---|---|---|---|---|
| `libkernel` | 128 | 0 | 128 | 0 | 0 |
| `libc` | 82 | 82 | 0 | 0 | 0 |
| `libSceGnmDriver` | 50 | 0 | 50 | 0 | 0 |
| `libSceHttp` | 31 | 0 | 31 | 0 | 0 |
| `libSceNpMatching2` | 23 | 0 | 20 | 0 | 3 |
| `libSceNpWebApi` | 23 | 0 | 23 | 0 | 0 |
| `libSceGameLiveStreaming` | 22 | 0 | 9 | 0 | 13 |
| `libSceNpManager` | 22 | 0 | 22 | 0 | 0 |
| `libSceNet` | 17 | 0 | 16 | 0 | 1 |
| `libSceLibcInternal` | 16 | 15 | 1 | 0 | 0 |
| `libSceAvPlayer` | 15 | 0 | 15 | 0 | 0 |
| `libSceVoiceQoS` | 13 | 0 | 13 | 0 | 0 |
| `libSceNgs2` | 12 | 0 | 12 | 0 | 0 |
| `libScePad` | 12 | 0 | 12 | 0 | 0 |
| `libSceNpScore` | 11 | 0 | 11 | 0 | 0 |
| `libSceNpTus` | 11 | 0 | 11 | 0 | 0 |
| `libSceAppContent` | 10 | 0 | 8 | 0 | 2 |
| `libSceMsgDialog` | 8 | 0 | 8 | 0 | 0 |
| `libScePlayGo` | 8 | 0 | 8 | 0 | 0 |
| `libSceSaveData` | 8 | 0 | 8 | 0 | 0 |
| `libSceFios2` | 8 | 8 | 0 | 0 | 0 |
| `libSceNpTrophy` | 7 | 0 | 7 | 0 | 0 |
| `libSceSaveDataDialog` | 7 | 0 | 7 | 0 | 0 |
| `libSceUserService` | 7 | 0 | 7 | 0 | 0 |
| `libSceVideoOut` | 7 | 0 | 7 | 0 | 0 |
| `libSceVideoRecording` | 7 | 0 | 7 | 0 | 0 |
| `libSceWebBrowserDialog` | 7 | 0 | 6 | 0 | 1 |
| `libSceAudioOut` | 6 | 0 | 6 | 0 | 0 |
| `libSceInvitationDialog` | 6 | 0 | 4 | 0 | 2 |
| `libSceNpCommerce` | 6 | 0 | 5 | 0 | 1 |
| `libSceNpParty` | 6 | 0 | 5 | 0 | 1 |
| `libSceNpProfileDialog` | 6 | 0 | 5 | 0 | 1 |
| `libSceSystemService` | 6 | 0 | 6 | 0 | 0 |
| `libSceNetCtl` | 5 | 0 | 5 | 0 | 0 |
| `libSceNpAuth` | 5 | 0 | 5 | 0 | 0 |
| `libSceRemoteplay` | 5 | 0 | 4 | 0 | 1 |
| `libSceErrorDialog` | 4 | 0 | 4 | 0 | 0 |
| `libSceImeDialog` | 4 | 0 | 4 | 0 | 0 |
| `libSceMouse` | 4 | 0 | 4 | 0 | 0 |
| `libSceScreenShot` | 4 | 0 | 4 | 0 | 0 |
| `libSceSharePlay` | 4 | 0 | 4 | 0 | 0 |
| `libSceIme` | 3 | 0 | 0 | 0 | 3 |
| `libSceSysmodule` | 3 | 0 | 3 | 0 | 0 |
| `libSceRtc` | 2 | 0 | 2 | 0 | 0 |
| `libSceSsl` | 2 | 0 | 2 | 0 | 0 |
| `libSceDiscMap` | 2 | 0 | 2 | 0 | 0 |
| `libSceCommonDialog` | 1 | 0 | 1 | 0 | 0 |
| `libSceNpCommon` | 1 | 0 | 1 | 0 | 0 |

## Missing (no game module, no PC-port HLE, not firmware)

| Library | NID | Name | Imported by |
|---|---|---|---|
| `libSceAppContent` | `CN7EbEV7MFU` |  | eboot.bin |
| `libSceAppContent` | `a5N7lAG0y2Q` |  | eboot.bin |
| `libSceGameLiveStreaming` | `3PSiwAzFISE` |  | eboot.bin |
| `libSceGameLiveStreaming` | `K0QxEbD7q+c` |  | eboot.bin |
| `libSceGameLiveStreaming` | `q-kxuaF7URU` |  | eboot.bin |
| `libSceGameLiveStreaming` | `MLvYI86FFAo` |  | eboot.bin |
| `libSceGameLiveStreaming` | `OIIm19xu+NM` |  | eboot.bin |
| `libSceGameLiveStreaming` | `hUY-mSOyGL0` |  | eboot.bin |
| `libSceGameLiveStreaming` | `QmQYwQ7OTJI` |  | eboot.bin |
| `libSceGameLiveStreaming` | `wBOQWjbWMfU` |  | eboot.bin |
| `libSceGameLiveStreaming` | `lZ2Sd0uEvpo` |  | eboot.bin |
| `libSceGameLiveStreaming` | `hggKhPySVgI` |  | eboot.bin |
| `libSceGameLiveStreaming` | `FcHBfHjFXkA` |  | eboot.bin |
| `libSceGameLiveStreaming` | `ZuX+zzz2DkA` |  | eboot.bin |
| `libSceGameLiveStreaming` | `6c2zGtThFww` |  | eboot.bin |
| `libSceIme` | `WmYDzdC4EHI` |  | eboot.bin |
| `libSceIme` | `RPydv-Jr1bc` |  | eboot.bin |
| `libSceIme` | `TmVP8LzcFcY` |  | eboot.bin |
| `libSceInvitationDialog` | `0zU0G+wiVLA` |  | eboot.bin |
| `libSceInvitationDialog` | `WWtCL5lzi7Y` |  | eboot.bin |
| `libSceNet` | `hLuXdjHnhiI` |  | eboot.bin |
| `libSceNpCommerce` | `NU3ckGHMFXo` |  | eboot.bin |
| `libSceNpMatching2` | `Iw2h0Jrrb5U` |  | eboot.bin |
| `libSceNpMatching2` | `uBESzz4CQws` |  | eboot.bin |
| `libSceNpMatching2` | `26vWrPAWJfM` |  | eboot.bin |
| `libSceNpParty` | `T2UOKf00ZN0` |  | eboot.bin |
| `libSceNpProfileDialog` | `wkwjz0Xdo2A` |  | eboot.bin |
| `libSceRemoteplay` | `g3PNjYKWqnQ` |  | eboot.bin |
| `libSceWebBrowserDialog` | `O7dIZQrwVFY` |  | eboot.bin |

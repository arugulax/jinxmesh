# MeshCore, as used by JinxMesh-MeshCore

The mesh core and the chat helpers of [MeshCore](https://github.com/meshcore-dev/MeshCore) (MIT, see
`LICENSE.meshcore.txt`), from commit `75b04ef06def54b348400cb1b138afb6749ffd4f`, unchanged but for one addition (an `ltoa()` for the
simulator in `helpers/TxtDataHelpers.cpp`, marked "JinxMesh"):

- `src/`: `Dispatcher`, `Mesh`, `Packet`, `Identity`, `Utils`, `MeshCore.h`
- `src/helpers/`: `BaseChatMesh`, `AdvertDataHelpers`, `TxtDataHelpers`, `UTF8Helpers.h`, `ContactInfo.h`,
  `ChannelDetails.h`, `StaticPoolPacketManager`, `SimpleMeshTables.h`
- `ed25519/`: the Ed25519 implementation MeshCore carries (its own license in `ed25519/license.txt`)

`src/base64.hpp` is not MeshCore's: it stands in for the base64 library MeshCore uses in one place.

Boards, sensors, displays, the companion protocol and the example programs are not here: the firmware has
its own. To update, copy the same files from a newer commit and note it above.

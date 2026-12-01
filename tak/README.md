# The dictionary of Meshtastic's TAK packets

`dict_non_aircraft.zstd` is the zstd dictionary that the Meshtastic apps and the ATAK plugin compress TAK
packets with (dictionary 0 of the wire format: positions, chat, markers, alerts and everything else that is
not an aircraft track). It is from [TAKPacket-SDK](https://github.com/meshtastic/TAKPacket-SDK) 0.11.0,
`dictionaries/dict_non_aircraft.zstd` (SHA-256
`541f70bbf325ff257482d139e525e480e945e70ea66a4c1b3ef85e46bbafc17f`), GPL-3.0.

Sender and receiver must hold the same dictionary. When the SDK changes it, packets from newer apps stop
being readable until this file is replaced; `tools/gen-takdict.py` of the JinxMesh repository then makes
`source/graphics/TFT/KeyboardViewTakDict.c` from it again.

# CDCEMU2000 UART Test (Windows)

Run **run-gui.cmd**. Python 3.12 and local pyserial are used; if needed run install.cmd. The GUI overrides BlueSuite's Tcl environment only within its own process. No system configuration changes.

UART: 38400 baud, 8N1, no hardware flow control. Select the Windows COM port. Use a level-compatible UART adapter. Do not flash or wire merely based on this software build.

UART/2 supported for playback, status, time and metadata; UART/3 adds the following. All commands are ASCII with CR/LF. Tagged requests `@<id> <command>` receive `RSP <id> ...`; untagged commands still work. ID 0..65535. PING, VERSION, CAPS, SNAPSHOT, DEVICE, LINK <0|1>, SELECT <0|1>, SWITCH. PING works without a Bluetooth link. Local submission is not peer acceptance.

Playback: PLAY, PAUSE, STOP, TOGGLE, NEXT, PREV; SEEK FF, SEEK REW (800 ms pulse), SEEK STOP. STATUS, TIME, GETSTATUS, META. VOL UP, VOL DOWN, VOL 0..100, VOL?, MUTE ON, MUTE OFF, MUTE? (all outputs). CODEC (SEID, sample rate, channel mode). SHUFFLE 1..3 and REPEAT 1..4. 
Pairing and device management: PAIR ON, PAIR OFF, RECONNECT, PDL <0..31>, NAME <PDL index>, CONNECT <PDL index>, DISCONNECT <PDL index>, REMOVE <PDL index> (disconnect first). PDL response: index, MAC, profile bits, connected. Name is a live remote-name request, not guaranteed for an out-of-range paired phone.
Calls: CALL ANSWER, CALL REJECT, CALL END, CALL STATE. 
Browsing: BROWSE NP <start>, BROWSE PLAYERS <start>, BROWSE FILES <start> (5 items/page). BPLAYER <player id>, BADDRESS <player id>, BPATH UP, BPATH DOWN <16 hex UID>, BPLAY NP <16 hex UID>, BPLAY FILES <16 hex UID>.
AVRCP support varies by phone and media app.
EVT LINK <index> UP|DOWN, EVT ACTIVE <index>, EVT STATE <sink numeric state>, EVT CALLSTATE <primary> <secondary> (65535 = not connected).
EVT TRACK <index> CHANGED|NONE; EVT STATUS <index> <status>; EVT TIME <index> <elapsed_ms> <duration_ms>, '?' = unavailable.
EVT META <index> <attribute_id> <charset_id> <offset_bytes> <original_bytes> <hex> and EVT META_END <index> OK|TRUNCATED|ERROR. Title=1, artist=2, album=3. Storage bounded at 96 bytes per attribute, partial UTF-8 bytes retained as HEX with original length; GUI marks truncation.
EVT NAME <MAC> <rnr_status> <hex>.
EVT BITEM <index> <type> <16hexUID> <charset_id> <original_bytes> <hex>; EVT BEND <index> <status>. Type 1 player, 2 folder, 3 media element; names capped at 48 bytes and original length reported.
EVT ACK <index> <request_id> <native_control> <avrcp_status> for tagged playback passthrough press/release, separate from RSP. 0 = success. Other AVRCP confirmations remain EVT CFM <index> <kind> <status> (kind 0 passthrough, 1 player settings); do not infer acceptance from OK DISPATCHED. GUI checks response and passthrough ACK deadlines separately. State/time events can coalesce and confirmation queue overflow is reported.

Build QCC3003 only. Shared source targets QCC3001/2 BGA/CSP, QCC3004/5 exist in ADK, but their normal-host transport, pin assignments, memory and configuration require separate validation. Current SW01 configuration is for QCC3003. USB application interfaces disabled, AHI over SPI, USB DFU settings retained; no hardware flash or playback test performed.

#ifndef SINK_UART_CONTROL_H
#define SINK_UART_CONTROL_H
#include <csrtypes.h>
void sinkUartControlInit(void);
void sinkUartPeerStatus(uint16 index,uint16 status);
void sinkUartPeerReset(uint16 index);
void sinkUartPeerConnected(uint16 index);
void sinkUartPeerReady(uint16 index);
void sinkUartPeerTrack(uint16 index,uint32 hi,uint32 lo,bool changed);
void sinkUartPeerTime(uint16 index,uint32 position,uint32 duration,bool has_duration);
void sinkUartPeerMetaPacket(uint16 index,uint16 packet,uint16 count,const uint8 *data,uint16 size);
void sinkUartPeerMetaFail(uint16 index);
bool sinkAvrcpUartRequestMetadata(uint16 index);
bool sinkAvrcpUartQueryPlayStatus(uint16 index);
#include <bdaddr.h>
void sinkUartPeerCfm(uint16 index,uint16 kind,uint16 status);
void sinkUartPeerAck(uint16 index,uint16 tag,uint16 control,uint16 status);
bool sinkUartGetCurrentTag(uint16 *tag);
void sinkUartActiveChanged(uint16 index);
void sinkUartBrowsePacket(uint16 index,uint16 status,const uint8 *data,uint16 size);
bool sinkAvrcpUartGetAddress(uint16 index,bdaddr *addr);
bool sinkAvrcpUartSupportsSettings(uint16 index);
bool sinkAvrcpUartReleaseSeek(uint16 index,bool forward);
#endif

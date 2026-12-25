#!/bin/bash

PROTO_OUT_DIR=proto
LIVEKIT_PROTO_DIR=external/livekit-protocol/protobufs
APP_PROTO_DIR=external/protocol/protos

# only the parts we use: others need psrpc, which we do not have
LIVEKIT_PROTOS=(
  livekit_models.proto
  livekit_metrics.proto
  livekit_rtc.proto
  logger/options.proto
)

mkdir -p $PROTO_OUT_DIR

FILES=""
for proto in "${LIVEKIT_PROTOS[@]}"; do
  FILES="$FILES $LIVEKIT_PROTO_DIR/$proto"
done
FILES="$FILES $APP_PROTO_DIR/*.proto"

protoc -I=$LIVEKIT_PROTO_DIR -I=$APP_PROTO_DIR --cpp_out=lite:$PROTO_OUT_DIR $FILES

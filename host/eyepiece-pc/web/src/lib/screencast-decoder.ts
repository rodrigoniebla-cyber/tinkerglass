import { avcDescription, lengthPrefixed, nalUnits } from "./preview-h264";

/** WebCodecs H.264 decoder for the live screencast stream. One Annex-B access unit per push(). */
export class ScreencastDecoder {
  private decoder: VideoDecoder | null = null;
  private waitingForKey = true;
  private lastTs = -1;
  private decoded = 0;
  private dropped = 0;
  private errorMessage: string | null = null;

  constructor(private readonly onFrame: (frame: VideoFrame) => void) {}

  push(annexB: Uint8Array, keyframe: boolean, timestampUs: number): void {
    if (typeof VideoDecoder === "undefined") {
      this.errorMessage = "VideoDecoder is not available";
      return;
    }
    const units = nalUnits(annexB);
    let decoder = this.decoder;
    if (decoder === null) {
      const desc = avcDescription(units);
      if (desc === undefined) return;
      decoder = new VideoDecoder({
        output: (frame) => this.emit(frame),
        error: (e) => this.fail(e),
      });
      decoder.configure({
        codec: desc.codec,
        description: desc.description,
        optimizeForLatency: true,
      });
      this.decoder = decoder;
      this.waitingForKey = true;
    }
    if (this.waitingForKey && !keyframe) return;
    if (decoder.decodeQueueSize > 4 && !keyframe) {
      this.waitingForKey = true;
      this.dropped++;
      return;
    }
    this.waitingForKey = false;
    decoder.decode(new EncodedVideoChunk({
      type: keyframe ? "key" : "delta",
      timestamp: timestampUs,
      data: lengthPrefixed(units),
    }));
  }

  private emit(frame: VideoFrame): void {
    if (frame.timestamp < this.lastTs) {
      frame.close();
      this.dropped++;
      return;
    }
    this.lastTs = frame.timestamp;
    this.decoded++;
    this.onFrame(frame);
  }

  private fail(e: DOMException): void {
    this.errorMessage = e.message;
    this.decoder?.close();
    this.decoder = null;
    this.waitingForKey = true;
  }

  reset(): void {
    this.decoder?.close();
    this.decoder = null;
    this.waitingForKey = true;
    this.lastTs = -1;
  }

  close(): void {
    this.reset();
  }

  get decodedCount(): number {
    return this.decoded;
  }
  get droppedCount(): number {
    return this.dropped;
  }
  get error(): string | null {
    return this.errorMessage;
  }
}

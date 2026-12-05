#pragma once
// Explicit, synchronous frame submission: timestamps never depend on wall time.
struct Recording {
  AVFormatContext *format = nullptr;
  AVCodecContext *codec = nullptr;
  AVFrame *frame = nullptr;
  AVPacket *packet = nullptr;
  SwsContext *scale = nullptr;
  AVStream *stream = nullptr;
  int width = 0, height = 0;
  int64_t count = 0;
  bool header = false, failed = false;
  ~Recording() {
    sws_freeContext(scale);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&codec);
    if (format) {
      if (!(format->oformat->flags & AVFMT_NOFILE))
        avio_closep(&format->pb);
      avformat_free_context(format);
    }
  }
  void drain() {
    for (;;) {
      int result = avcodec_receive_packet(codec, packet);
      if (result == AVERROR(EAGAIN) || result == AVERROR_EOF)
        return;
      Check(result, "Encode packet");
      av_packet_rescale_ts(packet, codec->time_base, stream->time_base);
      packet->stream_index = stream->index;
      int written = av_interleaved_write_frame(format, packet);
      av_packet_unref(packet);
      Check(written, "Write packet");
    }
  }
  void open(const std::string &file, int w, int h, int fps) {
    if (w < 1 || h < 1 || w > 8192 || h > 8192 || int64_t(w) * h > 33554432 ||
        fps < 1 || fps > 240)
      throw std::runtime_error("Recording dimensions/FPS out of range");
    if (std::filesystem::path(file).extension() != ".mkv")
      throw std::runtime_error("Lossless recording requires .mkv");
    width = w;
    height = h;
    Check(avformat_alloc_output_context2(&format, nullptr, "matroska",
                                         file.c_str()),
          "Create recording");
    const AVCodec *encoder = avcodec_find_encoder(AV_CODEC_ID_FFV1);
    if (!encoder)
      throw std::runtime_error("FFV1 encoder unavailable");
    codec = avcodec_alloc_context3(encoder);
    frame = av_frame_alloc();
    packet = av_packet_alloc();
    if (!codec || !frame || !packet)
      throw std::bad_alloc();
    codec->width = w;
    codec->height = h;
    codec->pix_fmt = AV_PIX_FMT_BGRA;
    codec->time_base = {1, fps};
    codec->framerate = {fps, 1};
    codec->thread_count = 1;
    if (format->oformat->flags & AVFMT_GLOBALHEADER)
      codec->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    Check(avcodec_open2(codec, encoder, nullptr), "Open FFV1 encoder");
    stream = avformat_new_stream(format, nullptr);
    if (!stream)
      throw std::bad_alloc();
    stream->time_base = codec->time_base;
    Check(avcodec_parameters_from_context(stream->codecpar, codec),
          "Recording parameters");
    if (!(format->oformat->flags & AVFMT_NOFILE))
      Check(avio_open(&format->pb, file.c_str(), AVIO_FLAG_WRITE),
            "Open recording output");
    Check(avformat_write_header(format, nullptr), "Recording header");
    header = true;
    frame->format = codec->pix_fmt;
    frame->width = w;
    frame->height = h;
    Check(av_frame_get_buffer(frame, 32), "Recording frame buffer");
    scale = sws_getContext(w, h, AV_PIX_FMT_RGBA, w, h, codec->pix_fmt,
                           SWS_POINT, nullptr, nullptr, nullptr);
    if (!scale)
      throw std::runtime_error("Recording pixel converter unavailable");
  }
  void submit(const Video_Frame &input) {
    if (failed)
      throw std::runtime_error(
          "Recording failed; stop and start a new recording");
    if (input.Version != 1 || !input.Pixels || input.Width != width ||
        input.Height != height || input.Stride < width * 4)
      throw std::runtime_error(
          "Recording requires matching top-down RGBA8 frame");
    Check(av_frame_make_writable(frame), "Writable recording frame");
    const uint8_t *pixels[] = {input.Pixels, nullptr, nullptr, nullptr};
    int stride[] = {input.Stride, 0, 0, 0};
    if (sws_scale(scale, pixels, stride, 0, height, frame->data,
                  frame->linesize) != height)
      throw std::runtime_error("Recording pixel conversion failed");
    frame->pts = count;
    Check(avcodec_send_frame(codec, frame), "Submit recording frame");
    drain();
    ++count;
  }
  void finish() {
    if (failed)
      throw std::runtime_error(
          "Recording previously failed; output may be incomplete");
    Check(avcodec_send_frame(codec, nullptr), "Flush recording");
    drain();
    Check(av_write_trailer(format), "Recording trailer");
    header = false;
  }
};
std::unique_ptr<Recording> Recorder;

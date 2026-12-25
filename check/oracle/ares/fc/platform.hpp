#pragma once
#include <ares/ares.hpp>
#include "oracle.hpp"

namespace {

struct OraclePlatform : ares::Platform {
  std::shared_ptr<vfs::directory> cartPak, diskPak;
  auto pak(ares::Node::Object node) -> std::shared_ptr<vfs::directory> override {
    std::string n = (const char*)node->name();
    if(n == "Famicom Disk System") return diskPak;
    return cartPak;
  }
  auto video(ares::Node::Video::Screen, const u32* data, u32 pitch, u32 width, u32 height) -> void override {
    orc::onVideo(data, pitch, width, height);
  }
  auto audio(ares::Node::Audio::Stream stream) -> void override {
    f64 samples[2];
    unsigned channels = stream->channels();
    while(stream->pending()) {
      stream->read(samples);
      orc::recAudio(samples, channels);
    }
  }
  auto input(ares::Node::Input::Input node) -> void override {
    if(auto button = std::dynamic_pointer_cast<ares::Core::Input::Button>(node)) {
      std::string n = (const char*)node->name();
      button->setValue(orc::buttonHeld(n));
    }
  }
};

}

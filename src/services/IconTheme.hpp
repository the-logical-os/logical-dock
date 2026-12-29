#pragma once

#include "core/Types.hpp"

#include <condition_variable>
#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ldock {

class IconTheme {
public:
  IconTheme();
  ~IconTheme();

  void reloadTheme();
  void clearSurfaceCaches();
  void clearThumbnailCache();

  int thumbEventFd() const { return thumbEventFd_; }
  bool processCompletedThumbnails();

  bool iconExists(const std::string &nameOrPath);
  std::string resolveIconPath(const std::string &nameOrPath);

  ltk::Image getIcon(const std::string &nameOrPath, int pixelSize);
  ltk::Image getMonochromeIcon(const std::string &nameOrPath, int pixelSize,
                               const Color &primary);
  ltk::Image getSquircleBackdrop(const std::string &nameOrPath, int tileSize);
  ltk::Image getImageThumbnail(const std::string &imagePath, int pixelSize,
                               bool asyncOnly = false);

private:
  struct ThumbCacheEntry {
    ltk::Image image;
    std::list<std::string>::iterator lruIt;
  };

  struct ThumbRequest {
    std::string key;
    std::string imagePath;
    int pixelSize = 0;
  };

  struct ThumbResult {
    std::string key;
    int width = 0;
    int height = 0;
    uint64_t generation = 0;
    std::vector<uint32_t> pixels;
  };

  void collectThemeChain(const std::string &themeName,
                         std::vector<std::string> &outChain);
  std::string findInSearchDirs(const std::string &iconName) const;

  void startThumbWorker();
  void stopThumbWorker();
  void thumbWorkerLoop();
  void enqueueThumbRequest(const std::string &key, const std::string &imagePath,
                           int pixelSize);
  void insertThumbLru(const std::string &key, ltk::Image image);
  bool decodeThumbnailPixels(const std::string &imagePath, int pixelSize,
                             int &outW, int &outH,
                             std::vector<uint32_t> &outPixels) const;

  std::vector<std::string> iconBaseDirs_;
  std::vector<std::string> themeChain_;
  std::vector<std::string> themeSearchDirs_;
  std::string xdgThumbNormalDir_;
  std::string xdgThumbLargeDir_;

  std::unordered_map<std::string, std::string> pathCache_;
  std::unordered_map<std::string, ltk::Image> iconCache_;
  std::unordered_map<std::string, ltk::Image> monoCache_;
  std::unordered_map<std::string, ltk::Image> backdropCache_;

  std::list<std::string> thumbLruOrder_;
  std::unordered_map<std::string, ThumbCacheEntry> thumbLruMap_;
  std::unordered_set<std::string> thumbFailedKeys_;

  int thumbEventFd_ = -1;
  std::mutex thumbMtx_;
  std::condition_variable thumbCv_;
  bool thumbStop_ = false;
  uint64_t thumbGeneration_ = 0;
  std::string thumbInFlightKey_;
  std::vector<ThumbRequest> thumbQueue_;
  std::vector<ThumbResult> thumbCompleted_;
  std::thread thumbThread_;
};

} // namespace ldock

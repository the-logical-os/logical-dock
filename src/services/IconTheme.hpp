#pragma once

#include "core/Types.hpp"
#include <cairo/cairo.h>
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

  // Returned surfaces are owned by IconTheme cache (do NOT destroy them)
  cairo_surface_t *getIconSurface(const std::string &nameOrPath, int pixelSize);
  cairo_surface_t *getMonochromeSurface(const std::string &nameOrPath,
                                        int pixelSize, const Color &primary);
  cairo_surface_t *getSquircleBackdropSurface(const std::string &nameOrPath,
                                              int tileSize);
  cairo_surface_t *getImageThumbnail(const std::string &imagePath,
                                     int pixelSize, bool asyncOnly = false);

private:
  struct ThumbCacheEntry {
    cairo_surface_t *surf = nullptr;
    std::list<std::string>::iterator lruIt;
  };

  struct ThumbRequest {
    std::string key;
    std::string imagePath;
    int pixelSize = 0;
  };

  struct ThumbResult {
    std::string key;
    int pixelSize = 0;
    uint64_t generation = 0;
    std::vector<uint32_t> pixels;
  };

  void collectThemeChain(const std::string &themeName,
                         std::vector<std::string> &outChain);
  std::string findInSearchDirs(const std::string &iconName) const;
  cairo_surface_t *loadRawSurface(const std::string &filePath, int targetSize,
                                  bool cropAspect);

  void startThumbWorker();
  void stopThumbWorker();
  void thumbWorkerLoop();
  void enqueueThumbRequest(const std::string &key, const std::string &imagePath,
                           int pixelSize);
  void insertThumbLru(const std::string &key, cairo_surface_t *surf);
  std::vector<uint32_t> decodeThumbnailPixels(const std::string &imagePath,
                                              int pixelSize) const;

  std::vector<std::string> iconBaseDirs_;
  std::vector<std::string> themeChain_;
  std::vector<std::string> themeSearchDirs_;
  std::string xdgThumbNormalDir_;
  std::string xdgThumbLargeDir_;

  std::unordered_map<std::string, std::string> pathCache_;
  std::unordered_map<std::string, cairo_surface_t *> iconCache_;
  std::unordered_map<std::string, cairo_surface_t *> monoCache_;
  std::unordered_map<std::string, cairo_surface_t *> backdropCache_;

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

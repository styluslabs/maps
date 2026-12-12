## application ... making a module just so we can have private defs
MODULE_BASE := .

MODULE_SOURCES = \
  app/src/mapsapp.cpp      \
  app/src/appmain.cpp      \
  app/src/mapsgui.cpp      \
  app/src/bookmarks.cpp    \
  app/src/mapsearch.cpp    \
  app/src/mapsources.cpp   \
  app/src/offlinemaps.cpp  \
  app/src/resources.cpp    \
  app/src/touchhandler.cpp \
  app/src/tracks.cpp       \
  app/src/trackplot.cpp    \
  app/src/routeeditor.cpp  \
  app/src/gpxfile.cpp      \
  app/src/util.cpp         \
  app/src/plugins.cpp      \
  app/src/offlinerouter.cpp \
  app/src/mapwidgets.cpp   \
  app/src/stylefns.cpp     \
  app/src/tangramfns.cpp   \
  deps/ugui/svggui.cpp         \
  deps/ugui/widgets.cpp        \
  deps/ugui/textedit.cpp       \
  deps/ugui/colorwidgets.cpp   \
  deps/usvg/geom.cpp           \
  deps/usvg/image.cpp          \
  deps/usvg/path2d.cpp         \
  deps/usvg/painter.cpp        \
  deps/usvg/svgnode.cpp        \
  deps/usvg/svgstyleparser.cpp \
  deps/usvg/svgparser.cpp      \
  deps/usvg/svgpainter.cpp     \
  deps/usvg/svgwriter.cpp      \
  deps/usvg/cssparser.cpp      \
  deps/nanovgXC/src/nanovg.c   \
  deps/pugixml/src/pugixml.cpp \
  deps/easyexif/exif.cpp

MODULE_INC_PRIVATE = deps deps/nanovgXC/src deps/pugixml/src deps/easyexif deps/nfd/src/include app/src app/include tangram-es/platforms/common
MODULE_DEFS_PRIVATE = PUGIXML_NO_XPATH PUGIXML_NO_EXCEPTIONS SVGGUI_NO_SDL

include $(ADD_MODULE)

$(OBJDIR)/$(MODULE_BASE)/app/src/mapsapp.$(OBJEXT): DEFS_PRIVATE += MAPS_GIT_REV=$(GIT_REV) MAPS_GIT_DATE=$(GIT_DATE) MAPS_GIT_COUNT=$(VERSION_CODE) MAPS_GIT_TAG=$(GIT_DESCRIBE)

# always rebuild source w/ version info for distribution packages (FORCE is never up to date; goal is always
#  given explicitly for packages, so FORCE can't become the default goal)
ifneq ($(PACKAGE_BUILD),)
$(OBJDIR)/$(MODULE_BASE)/app/src/mapsapp.$(OBJEXT): FORCE
.PHONY: FORCE
FORCE:
endif

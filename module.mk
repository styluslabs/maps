## application ... making a module just so we can have private defs
MODULE_BASE := .

MODULE_SOURCES = \
  app/src/mapsapp.cpp      \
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
  $(STYLUSLABS_DEPS)/ugui/svggui.cpp         \
  $(STYLUSLABS_DEPS)/ugui/widgets.cpp        \
  $(STYLUSLABS_DEPS)/ugui/textedit.cpp       \
  $(STYLUSLABS_DEPS)/ugui/colorwidgets.cpp   \
  $(STYLUSLABS_DEPS)/ulib/geom.cpp           \
  $(STYLUSLABS_DEPS)/ulib/image.cpp          \
  $(STYLUSLABS_DEPS)/ulib/path2d.cpp         \
  $(STYLUSLABS_DEPS)/ulib/painter.cpp        \
  $(STYLUSLABS_DEPS)/usvg/svgnode.cpp        \
  $(STYLUSLABS_DEPS)/usvg/svgstyleparser.cpp \
  $(STYLUSLABS_DEPS)/usvg/svgparser.cpp      \
  $(STYLUSLABS_DEPS)/usvg/svgpainter.cpp     \
  $(STYLUSLABS_DEPS)/usvg/svgwriter.cpp      \
  $(STYLUSLABS_DEPS)/usvg/cssparser.cpp      \
  $(STYLUSLABS_DEPS)/nanovgXC/src/nanovg.c   \
  $(STYLUSLABS_DEPS)/pugixml/src/pugixml.cpp \
  deps/easyexif/exif.cpp

MODULE_INC_PRIVATE = $(STYLUSLABS_DEPS) $(STYLUSLABS_DEPS)/nanovgXC/src $(STYLUSLABS_DEPS)/pugixml/src deps/easyexif deps/nfd/src/include app/src app/include tangram-es/platforms/common
MODULE_DEFS_PRIVATE = PUGIXML_NO_XPATH PUGIXML_NO_EXCEPTIONS SVGGUI_NO_SDL

include $(ADD_MODULE)

$(OBJDIR)/$(MODULE_BASE)/app/src/mapsapp.$(OBJEXT): DEFS_PRIVATE += MAPS_GIT_REV=$(GIT_REV) MAPS_GIT_DATE=$(GIT_DATE) MAPS_GIT_COUNT=$(GIT_TAGCOUNT) MAPS_GIT_TAG=$(GIT_DESCRIBE)

# always rebuild source w/ version info for distribution packages (FORCE is never up to date; goal is always
#  given explicitly for packages, so FORCE can't become the default goal)
ifneq ($(PACKAGE_BUILD),)
$(OBJDIR)/$(MODULE_BASE)/app/src/mapsapp.$(OBJEXT): FORCE
.PHONY: FORCE
FORCE:
endif

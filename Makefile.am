bin_PROGRAMS = satipclient

satipclient_SOURCES = \
	log.cpp \
	timer.cpp \
	manager.cpp \
	main.cpp \
	option.cpp \
	session.cpp \
	config.cpp \
	satipconfig.cpp \
	rtsp.cpp \
	rtp.cpp \
	psi.cpp \
	vtuner.cpp

satipclient_LDADD =

if HAVE_HDHOMERUN
satipclient_SOURCES += \
	hdhrconfig.cpp \
	hdhrcontrol.cpp \
	hdhrstream.cpp \
	hdhrsession.cpp

satipclient_LDADD += -lhdhomerun
endif

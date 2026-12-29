/*
 * satip: hdhomerun device control
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef _HDHRCONTROL_H_
#define _HDHRCONTROL_H_

#include <string>

#include "hdhrconfig.h"
#include "option.h"
#include "tunerstatus.h"

struct hdhomerun_device_t;
class hdhrStream;

/* one physical tuner of one hdhomerun, driven from the session thread */
class hdhrControl : public tunerStatus
{
public:
	hdhrControl(hdhrConfig* config, vtunerOpt* settings, hdhrStream* stream);
	virtual ~hdhrControl();

	/* called once per session loop iteration */
	void handleStatus();
	int getPollTimeout();

	/* tunerStatus */
	bool hasLock();
	int getSignalStrength();
	int getSignalQuality();
	void unset();

private:
	bool openDevice();
	void closeDevice();
	bool claimTuner(int from = 0);
	bool tryNextTuner();
	void releaseTuner();
	bool applyChannel();
	void switchToHttp();
	const std::string& supportedChannelmaps();
	void applyFilter();
	bool applyTarget();
	void pollStatus();
	void stopStreaming();

	hdhrConfig* m_config;
	vtunerOpt* m_settings;
	hdhrStream* m_stream;
	int m_transport;               /* what was configured */
	bool m_http;                   /* what we are using now */
	int64_t m_lock_deadline;       /* when to give up on the tuner in use */
	int64_t m_data_deadline;       /* locked: when to give up on data arriving */
	unsigned int m_device_ip;
	std::string m_base_url;        /* the api, not the stream port */
	bool m_legacy;                 /* no http on this one */

	struct hdhomerun_device_t* m_device;
	int m_tuner;              /* physical tuner in use, -1 when none */
	int m_tuner_first;        /* auto: the one the search started at */
	unsigned int m_tuner_count;

	std::string m_channelmaps;   /* what the device offers, read once */
	std::string m_channelmap_set; /* what we last configured, "" if nothing */
	std::string m_channel_set;
	std::string m_filter_set;
	bool m_target_set;

	/* status, as the dvb api wants it: 0..65535 */
	bool m_has_lock;
	int m_signal_strength;
	int m_signal_quality;

	int64_t m_next_status_poll;
	int64_t m_next_open_retry;
};

#endif /* _HDHRCONTROL_H_ */

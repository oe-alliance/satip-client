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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <arpa/inet.h>

#include <hdhomerun/hdhomerun.h>

#include "hdhrcontrol.h"
#include "hdhrstream.h"
#include "log.h"

#define STATUS_POLL_INTERVAL	500
#define OPEN_RETRY_INTERVAL	5000
/* the device serves the stream here, and reports nothing about the signal */
#define HTTP_STREAM_PORT	5004
#define HTTP_ASSUMED_SIGNAL	(65535 * 3 / 4)
/* auto: how long the device protocol gets to produce a lock */
#define FALLBACK_TIMEOUT	4000
#define DATA_FALLBACK_TIMEOUT	6000
#define MAX_DISCOVER_DEVICES	8

static int64_t now_msec()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* the device reports 0..100, the dvb api wants 0..65535 */
static int scale_percent(unsigned int percent)
{
	if (percent > 100)
		percent = 100;

	return (int)(percent * 65535 / 100);
}

hdhrControl::hdhrControl(hdhrConfig* config, vtunerOpt* settings, hdhrStream* stream)
	:m_config(config), m_settings(settings), m_stream(stream),
	m_transport(settings->m_hdhr_transport), m_http(false),
	m_lock_deadline(0), m_data_deadline(0), m_tuner_first(0), m_device_ip(0), m_legacy(false),
	m_device(NULL), m_tuner(-1), m_tuner_count(0), m_target_set(false),
	m_has_lock(false), m_signal_strength(0), m_signal_quality(0),
	m_next_status_poll(0), m_next_open_retry(0)
{
}

hdhrControl::~hdhrControl()
{
	closeDevice();
}

void hdhrControl::closeDevice()
{
	if (!m_device)
		return;

	releaseTuner();
	hdhomerun_device_destroy(m_device);
	m_device = NULL;
	m_channelmaps.clear();
	m_channelmap_set.clear();
}

void hdhrControl::stopStreaming()
{
	if (!m_device || m_http)
		return;

	hdhomerun_device_set_tuner_target(m_device, "none");
	hdhomerun_device_set_tuner_channel(m_device, "none");
}

/* discovery even with a configured address: only it reports the tuner count */
bool hdhrControl::openDevice()
{
	struct hdhomerun_discover_device_t found[MAX_DISCOVER_DEVICES];

	uint32_t target_ip = 0;
	if (!m_settings->m_ipaddr.empty())
		target_ip = ntohl(inet_addr(m_settings->m_ipaddr.c_str()));

	uint32_t wanted_id = m_settings->m_hdhr_device_id ?
		m_settings->m_hdhr_device_id : HDHOMERUN_DEVICE_ID_WILDCARD;

	int count = hdhomerun_discover_find_devices_custom_v2(target_ip,
		HDHOMERUN_DEVICE_TYPE_TUNER, wanted_id, found, MAX_DISCOVER_DEVICES);

	if (count <= 0)
	{
		DEBUG(MSG_HW, "no hdhomerun found (id %08X, ip '%s')\n",
			wanted_id, m_settings->m_ipaddr.c_str());
		return false;
	}

	struct hdhomerun_discover_device_t* dev = &found[0];
	m_tuner_count = dev->tuner_count;
	m_device_ip = dev->ip_addr;
	m_base_url = dev->base_url;
	m_legacy = dev->is_legacy;

	struct in_addr addr;
	addr.s_addr = htonl(dev->ip_addr);
	INFO(MSG_HW, "found hdhomerun %08X at %s, %u tuner(s)\n",
		dev->device_id, inet_ntoa(addr), m_tuner_count);

	m_device = hdhomerun_device_create(dev->device_id, dev->ip_addr, 0, NULL);
	if (!m_device)
	{
		ERROR(MSG_HW, "cannot create hdhomerun device handle\n");
		return false;
	}

	INFO(MSG_HW, "device channelmaps: %s\n", supportedChannelmaps().c_str());

	/* a legacy device has no http, whatever was configured */
	m_http = (m_transport == HDHR_TRANSPORT_HTTP) && !m_legacy;

	if (m_transport == HDHR_TRANSPORT_HTTP && m_legacy)
		ERROR(MSG_HW, "legacy device serves no http, using the device protocol\n");
	else if (!m_legacy)
		INFO(MSG_HW, "http base url %s\n", m_base_url.c_str());

	return true;
}

/* the channel maps of /sys/features, so a wrong one can be named */
const std::string& hdhrControl::supportedChannelmaps()
{
	if (!m_channelmaps.empty() || !m_device)
		return m_channelmaps;

	/* the library writes into the prefix buffer */
	char prefix[] = "channelmap: ";
	char* supported = NULL;

	if (hdhomerun_device_get_supported(m_device, prefix, &supported) > 0 && supported)
		m_channelmaps = supported;
	else
		m_channelmaps = "unknown";

	return m_channelmaps;
}

void hdhrControl::releaseTuner()
{
	m_lock_deadline = 0;
	m_data_deadline = 0;

	if (m_http)
	{
		m_stream->clearSource();
		m_channel_set.clear();
		return;
	}

	if (!m_device || m_tuner < 0)
		return;

	stopStreaming();
	hdhomerun_device_tuner_lockkey_release(m_device);
	DEBUG(MSG_HW, "released tuner %d\n", m_tuner);

	m_tuner = -1;
	m_channel_set.clear();
	m_filter_set.clear();
	m_target_set = false;
}

/* hold a tuner with a lockkey; tuner:auto takes the first free one */
bool hdhrControl::claimTuner(int from)
{
	int first = from;
	int last = (int)m_tuner_count - 1;

	if (m_settings->m_hdhr_tuner >= 0)
	{
		first = last = m_settings->m_hdhr_tuner;
		if (first >= (int)m_tuner_count)
		{
			ERROR(MSG_HW, "tuner %d requested, device has %u\n",
				first, m_tuner_count);
			return false;
		}
	}

	m_tuner_first = first;

	for (int tuner = first; tuner <= last; tuner++)
	{
		if (hdhomerun_device_set_tuner(m_device, (unsigned int)tuner) <= 0)
			continue;

		char* error = NULL;
		if (hdhomerun_device_tuner_lockkey_request(m_device, &error) > 0)
		{
			m_tuner = tuner;
			INFO(MSG_HW, "using tuner %d\n", tuner);
			return true;
		}

		DEBUG(MSG_HW, "tuner %d not available: %s\n", tuner,
			error ? error : "in use");
	}

	ERROR(MSG_HW, "no free tuner on the device\n");
	return false;
}

/* Leave a tuner that will not lock and take the next one of the device. */
bool hdhrControl::tryNextTuner()
{
	if (m_settings->m_hdhr_tuner >= 0)
		return false;          /* the slot named its tuner, respect that */

	if (m_tuner < 0 || m_tuner + 1 > (int)m_tuner_count - 1)
		return false;

	int next = m_tuner + 1;
	WARN(MSG_HW, "no lock on tuner %d, trying tuner %d\n", m_tuner, next);

	releaseTuner();

	if (!claimTuner(next))
	{
		/* nothing free beyond it: take the one we had back if we can */
		claimTuner(m_tuner_first);
		return false;
	}

	if (!applyChannel())
		return false;

	if (!m_target_set && !applyTarget())
		return false;

	applyFilter();
	pollStatus();
	return true;
}

/* "http://192.168.0.100:5004" as reported by discovery, with a fallback */
/* auto only: the device protocol did not deliver, take the other way */
void hdhrControl::switchToHttp()
{
	WARN(MSG_HW, "no lock over the device protocol, falling back to http\n");

	releaseTuner();
	m_http = true;

	if (applyChannel())
		pollStatus();
}

bool hdhrControl::applyChannel()
{
	if (m_http)
	{
		std::string path = m_config->getHttpPath();
		if (path.empty())
			return false;

		struct in_addr addr;
		addr.s_addr = htonl(m_device_ip);

		INFO(MSG_HW, "tune %s\n", path.c_str());
		m_stream->setSource(inet_ntoa(addr), HTTP_STREAM_PORT, path);
		m_channel_set = path;
		return true;
	}

	std::string channelmap = m_config->getChannelmap();
	if (!channelmap.empty() && channelmap != m_channelmap_set)
	{
		if (hdhomerun_device_set_tuner_channelmap(m_device, channelmap.c_str()) <= 0)
			ERROR(MSG_HW, "cannot set channelmap '%s', device offers: %s\n",
				channelmap.c_str(), supportedChannelmaps().c_str());
		else
			m_channelmap_set = channelmap;
	}

	std::string channel = m_config->getChannelString();
	if (channel == "none")
		return false;

	INFO(MSG_HW, "tune %s\n", channel.c_str());
	if (hdhomerun_device_set_tuner_channel(m_device, channel.c_str()) <= 0)
	{
		ERROR(MSG_HW, "tuning to '%s' failed\n", channel.c_str());
		return false;
	}

	m_channel_set = channel;
	/* the device resets the filter to pass-all on a channel change */
	m_filter_set = "0x0000-0x1FFF";
	return true;
}

void hdhrControl::applyFilter()
{
	std::string filter = m_config->getFilterString();
	if (filter == m_filter_set)
		return;

	if (hdhomerun_device_set_tuner_filter(m_device, filter.c_str()) <= 0)
	{
		ERROR(MSG_HW, "cannot set filter '%s'\n", filter.c_str());
		return;
	}

	DEBUG(MSG_HW, "filter %s\n", filter.c_str());
	m_filter_set = filter;
}

bool hdhrControl::applyTarget()
{
	uint32_t local = hdhomerun_device_get_local_machine_addr(m_device);
	if (!local)
	{
		ERROR(MSG_HW, "cannot determine the local address for the stream\n");
		return false;
	}

	struct in_addr addr;
	addr.s_addr = htonl(local);

	char target[64];
	snprintf(target, sizeof(target), "udp://%s:%d", inet_ntoa(addr), m_stream->getPort());

	if (hdhomerun_device_set_tuner_target(m_device, target) <= 0)
	{
		ERROR(MSG_HW, "cannot set target '%s'\n", target);
		return false;
	}

	INFO(MSG_HW, "streaming to %s\n", target);
	m_target_set = true;
	return true;
}

void hdhrControl::pollStatus()
{
	if (m_http)
	{
		/* http gives no signal values, a running stream is the whole
		   evidence that the device locked */
		m_has_lock = m_stream->isReceiving();
		m_signal_strength = m_has_lock ? HTTP_ASSUMED_SIGNAL : 0;
		m_signal_quality = m_has_lock ? HTTP_ASSUMED_SIGNAL : 0;
		return;
	}

	struct hdhomerun_tuner_status_t status;

	if (hdhomerun_device_get_tuner_status(m_device, NULL, &status) <= 0)
	{
		DEBUG(MSG_HW, "status request failed\n");
		return;
	}

	m_has_lock = status.lock_supported;
	m_signal_strength = scale_percent(status.signal_strength);
	m_signal_quality = scale_percent(status.signal_to_noise_quality);

	DEBUG(MSG_HW, "status: ch=%s lock=%s ss=%u snq=%u seq=%u bps=%u\n",
		status.channel, status.lock_str, status.signal_strength,
		status.signal_to_noise_quality, status.symbol_error_quality,
		status.raw_bits_per_second);
}

void hdhrControl::handleStatus()
{
	int64_t now = now_msec();

	if (!m_device)
	{
		if (now < m_next_open_retry)
			return;

		m_next_open_retry = now + OPEN_RETRY_INTERVAL;

		if (!openDevice())
		{
			closeDevice();
			return;
		}
	}

	t_channel_status channel_status = m_config->getChannelStatus();

	/* Setting the channel again restarts the device's search, so a repeat
	   of the channel in use is acknowledged and nothing else. */
	if (channel_status == CONFIG_STATUS_CHANNEL_CHANGED && !m_channel_set.empty() &&
		(m_http ? m_config->getHttpPath() : m_config->getChannelString()) == m_channel_set)
	{
		m_config->channelApplied();
		channel_status = CONFIG_STATUS_CHANNEL_STABLE;
	}

	if (channel_status == CONFIG_STATUS_CHANNEL_CHANGED)
	{
		unset();

		/* claim on tune: a device drops the lock of an idle client */
		if (!m_http && m_tuner < 0 && !claimTuner())
		{
			m_config->channelApplied();
			m_next_open_retry = now + OPEN_RETRY_INTERVAL;
			return;
		}

		if (!applyChannel())
		{
			m_config->channelApplied();

			/* the device refused the channel, http may still take it */
			if (m_transport == HDHR_TRANSPORT_AUTO && !m_http && !m_legacy)
				switchToHttp();

			return;
		}

		m_config->channelApplied();

		if (!m_http)
		{
			if (!m_target_set && !applyTarget())
				return;

			applyFilter();
			m_config->pidsApplied();
		}

		/* give the tuner a moment to produce a lock: without one there is
		   another tuner to try, and under auto the other transport after that */
		m_lock_deadline = m_http ? 0 : now + FALLBACK_TIMEOUT;
		m_data_deadline = 0;

		/* a device reports no lock for about a second after a tune */
		pollStatus();
		m_next_status_poll = now + STATUS_POLL_INTERVAL;
		return;
	}

	if (channel_status == CONFIG_STATUS_CHANNEL_INVALID)
	{
		if (m_http || m_tuner >= 0)
		{
			releaseTuner();
			unset();
		}
		return;
	}

	if (!m_http && m_config->getPidStatus() == CONFIG_STATUS_PID_CHANGED)
	{
		applyFilter();
		m_config->pidsApplied();
	}

	if (now >= m_next_status_poll)
	{
		m_next_status_poll = now + STATUS_POLL_INTERVAL;
		pollStatus();
	}

	if (m_lock_deadline && now >= m_lock_deadline)
	{
		m_lock_deadline = 0;

		if (m_has_lock)
		{
			/* Locked, so watch our own end of the wire: the device reports a
			   healthy bitrate whether or not the stream reaches us. */
			m_data_deadline = now + DATA_FALLBACK_TIMEOUT;
		}
		else if (tryNextTuner())
		{
			m_lock_deadline = now + FALLBACK_TIMEOUT;
		}
		else if (m_transport == HDHR_TRANSPORT_AUTO && !m_legacy)
		{
			switchToHttp();
		}
	}

	if (m_data_deadline && now >= m_data_deadline)
	{
		m_data_deadline = 0;

		if (!m_http && !m_stream->isReceiving())
		{
			if (m_transport == HDHR_TRANSPORT_AUTO && !m_legacy)
			{
				WARN(MSG_HW, "tuner %d is locked and nothing arrives\n", m_tuner);
				switchToHttp();
			}
			else
			{
				/* Nothing left to try, and every value looks right. */
				ERROR(MSG_HW, "tuner %d is locked but no stream arrives from "
					"%s: check that udp to this receiver is not blocked\n",
					m_tuner, m_base_url.empty() ? "the device" : m_base_url.c_str());
			}
		}
	}
}

int hdhrControl::getPollTimeout()
{
	if (!m_device || (!m_http && m_tuner < 0))
		return OPEN_RETRY_INTERVAL;

	int64_t remaining = m_next_status_poll - now_msec();
	if (remaining < 0)
		return 0;

	return (int)remaining;
}

bool hdhrControl::hasLock()
{
	return m_has_lock;
}

int hdhrControl::getSignalStrength()
{
	return m_signal_strength;
}

int hdhrControl::getSignalQuality()
{
	return m_signal_quality;
}

void hdhrControl::unset()
{
	m_has_lock = false;
	m_signal_strength = 0;
	m_signal_quality = 0;
}

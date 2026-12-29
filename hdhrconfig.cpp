/*
 * satip: hdhomerun specific tuning parameters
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
#include <sstream>

#include "hdhrconfig.h"
#include "log.h"
#include "option.h"

/* the autoNt forms name the bandwidth and leave the modulation to the device */
const char* hdhrConfig::terrestrialModulation()
{
	switch (m_bandwidth)
	{
		case 6000000:	return "auto6t";
		case 7000000:	return "auto7t";
		case 8000000:	return "auto8t";
		default:	break;
	}

	DEBUG(MSG_MAIN, "no usable DTV_BANDWIDTH_HZ (%d), leaving it to the device\n",
		m_bandwidth);
	return "auto";
}

std::string hdhrConfig::getChannelString()
{
	std::ostringstream channel;

	if (!m_raw_frequency)
		return "none";

	switch (m_fe_type)
	{
		case FE_TYPE_TERRESTRIAL:
			channel << terrestrialModulation();
			break;

		case FE_TYPE_CABLE:
			/* the channelmap settles the raster, the device detects qam */
			channel << "auto";
			break;

		default:
			ERROR(MSG_MAIN, "hdhomerun has no frontend for fe_type %d\n", m_fe_type);
			return "none";
	}

	channel << ':' << m_raw_frequency;
	return channel.str();
}

std::string hdhrConfig::getFilterString()
{
	if (m_settings->m_hdhr_full_mux)
		return "0x0000-0x1FFF";

	std::set<int> pids;
	collectActivePids(pids);
	addCaPids(pids);

	/* nothing requested yet */
	if (pids.empty())
		return "0x0000-0x1FFF";

	/* tables enigma2 always wants */
	pids.insert(0x0000); /* PAT */
	pids.insert(0x0010); /* NIT */
	pids.insert(0x0011); /* SDT */
	pids.insert(0x0012); /* EIT */
	pids.insert(0x0014); /* TDT */

	std::ostringstream filter;
	for (std::set<int>::const_iterator it = pids.begin(); it != pids.end(); ++it)
	{
		if (it != pids.begin())
			filter << ' ';

		char buf[16];
		snprintf(buf, sizeof(buf), "0x%04x", *it);
		filter << buf;
	}

	return filter.str();
}

void hdhrConfig::channelApplied()
{
	m_status = CONFIG_STATUS_CHANNEL_STABLE;
}

void hdhrConfig::pidsApplied()
{
	commitPidStates();
	notifyPidList();
	updatePidStatus();
}

/* The http form carries no modulation: the device takes the bandwidth
 * from its own channel map. */
std::string hdhrConfig::getHttpPath()
{
	if (!m_raw_frequency)
		return "";

	std::ostringstream path;

	if (m_settings->m_hdhr_tuner >= 0)
		path << "/tuner" << m_settings->m_hdhr_tuner;
	else
		path << "/auto";

	path << "/ch" << m_raw_frequency;
	return path.str();
}

std::string hdhrConfig::getChannelmap()
{
	if (!m_settings->m_hdhr_channelmap.empty())
		return m_settings->m_hdhr_channelmap;

	/* regional, no sensible default */
	return "";
}

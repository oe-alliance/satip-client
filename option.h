/*
 * satip: option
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

#ifndef __OPTION_H__
#define __OPTION_H__

#include <string>
#include <map>
#include <set>
#include <vector>

#include "_config.h"

bool modelCheck();

/* how the stream gets here: try the device protocol and fall back to
 * http, or pin one of the two */
enum
{
	HDHR_TRANSPORT_AUTO = 0,
	HDHR_TRANSPORT_UDP,
	HDHR_TRANSPORT_HTTP
};

class vtunerOpt
{
public:
	std::string m_vtuner_type;
	std::string m_ipaddr;
	bool m_tcpdata;
	int m_fe_type;
	int m_fe_number;
	bool m_force_plts;
        std::string m_port;

	/* request ecm/emm pids for the active services (see psi.h) */
	bool m_ca_pids;
	/* also request the CAT and the emm pids it announces */
	bool m_ca_emm;
	/* only request ca pids of these caids, empty = all of them */
	std::set<int> m_ca_caids;

	/* hdhomerun backend */
	unsigned int m_hdhr_device_id;   /* 0: address by ip */
	int m_hdhr_tuner;                /* -1: any free one */
	std::string m_hdhr_channelmap;   /* au-bcast, eu-bcast, ... */
	bool m_hdhr_full_mux;
	int m_hdhr_transport;           /* see HDHR_TRANSPORT_* */

	vtunerOpt():m_tcpdata(0),m_fe_type(-1),m_fe_number(0),m_force_plts(false),
		m_ca_pids(false),m_ca_emm(true),
		m_hdhr_device_id(0),m_hdhr_tuner(-1),m_hdhr_full_mux(true),
		m_hdhr_transport(HDHR_TRANSPORT_AUTO)
	{
	}

	bool isAvailable()
	{
		if (m_fe_type == -1)
			return false;

		if (m_vtuner_type == "satip_client")
			return !m_ipaddr.empty();

		if (m_vtuner_type == "hdhomerun")
			return m_hdhr_device_id != 0 || !m_ipaddr.empty();

		return false;
	}
};

class optParser
{
	std::map<int, vtunerOpt> m_settings;
	void dump();
	std::vector<std::string> split(const std::string &line, char delim);
	void load();

public:
	optParser();
	virtual ~optParser();
	bool isEmpty();
	std::map<int, vtunerOpt>* getData() { return &m_settings; }
	
};

#endif //__OPTION_H__


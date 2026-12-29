/*
 * satip: SAT>IP specific tuning parameters (RTSP query strings)
 *
 * Copyright (C) 2014  mc.fishdish@gmail.com
 * DVB-C and DVB-T(2) support added by ferranti@topmail.net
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

#include <stdlib.h>
#include <stdio.h>
#ifndef __uint32_t_defined
#include <stdint.h>
#endif
#include <sstream> // std::ostringstream

#include "satipconfig.h"
#include "log.h"
#include "option.h"

static uint32_t pls_root2gold(uint32_t root)
{
	uint32_t x, g;

	for (g = 0, x = 1; g < 0x3ffff; g++)  {
		if (root == x)
			return g;
		x = (((x ^ (x >> 7)) & 1) << 17) | (x >> 1);
	}
	return 0x3ffff;
}

std::string satipConfig::getTuningData()
{
	std::string data;
	std::ostringstream oss_data;

	if (m_settings->m_fe_number > 0)
		oss_data << "&fe=" << m_settings->m_fe_number;

	if (m_fe_type == FE_TYPE_SAT)
	{
		oss_data << "&src=" << m_signal_source;

		/* frequency */
		if (m_frequency%10)
			oss_data << "&freq=" << m_frequency/10 << '.' << m_frequency%10;

		else
			oss_data << "&freq=" << m_frequency/10;

		/* polarisation */
		switch (m_pol)
		{
			case CONFIG_POL_HORIZONTAL: oss_data << "&pol=h"; break;
			case CONFIG_POL_VERTICAL: 	oss_data << "&pol=v"; break;
			default: 					oss_data << "&pol=h"; break;
		}

		/* modulation system */
		switch (m_msys)
		{
			case SYS_DVBS: 	oss_data << "&msys=dvbs"; break;
			case SYS_DVBS2: oss_data << "&msys=dvbs2"; break;
			default: 		oss_data << "&msys=dvbs"; break;
		}

		/* symbol rate */
		oss_data << "&sr=" << m_symrate;

		/* fec inner */
		switch (m_fec)
		{
			case FEC_1_2:	oss_data << "&fec=12"; break;
			case FEC_2_3:	oss_data << "&fec=23"; break;
			case FEC_3_4:	oss_data << "&fec=34"; break;
			case FEC_5_6:	oss_data << "&fec=56"; break;
			case FEC_7_8:	oss_data << "&fec=78"; break;
			case FEC_8_9:	oss_data << "&fec=89"; break;
			case FEC_3_5:	oss_data << "&fec=35"; break;
			case FEC_4_5:	oss_data << "&fec=45"; break;
			case FEC_9_10:	oss_data << "&fec=910"; break;
			default:	break;
		}

        /* rolloff */
        switch (m_rolloff)
        {
            case ROLLOFF_35:	oss_data << "&ro=0.35"; break;
            case ROLLOFF_20:	oss_data << "&ro=0.20"; break;
            case ROLLOFF_25:	oss_data << "&ro=0.25"; break;
            default:            oss_data << "&ro=0.35"; break;
        }

        /* modulation type */
        switch (m_mtype)
        {
            case QPSK:	oss_data << "&mtype=qpsk"; break;
            case PSK_8:	oss_data << "&mtype=8psk"; break;
            default:	oss_data << "&mtype=qpsk"; break;
        }

        /* pilots */
        if(m_settings->m_force_plts)
            m_pilot = PILOT_ON;
        else
            m_pilot = PILOT_OFF;

        switch (m_pilot)
        {
            case PILOT_ON: 	oss_data << "&plts=on"; break;
            case PILOT_OFF: oss_data << "&plts=off"; break;
            default: break;
        }

		if (m_msys == SYS_DVBS2)
		{
			unsigned int _pls_code = m_pls_code;
			if ((unsigned int)m_plpid != NO_STREAM_ID_FILTER) {
				/* input stream identificator (isi) */
				oss_data << "&isi=" << (m_plpid & 0xFF);
				/* old format */
				if (m_plpid > 255) {
					unsigned int mode = (m_plpid >> 26) & 3;
					_pls_code = (m_plpid >> 8) & 0x3FFFF;
					if (mode == 0) /* ROOT - convert to GOLD */
						_pls_code = pls_root2gold(_pls_code);
				}
			}
			if (_pls_code > 0) {
				/* pls code */
				oss_data << "&plsc=" << _pls_code;
			}
		}
	}
	else if (m_fe_type == FE_TYPE_CABLE)
	{
		/* frequency */
		if (m_frequency%10)
			oss_data << "&freq=" << m_frequency/10 << '.' << m_frequency%10;

		else
			oss_data << "&freq=" << m_frequency/10;

		/* modulation system */
		oss_data << "&msys=dvbc";

		/* modulation type */
		switch (m_mtype)
		{
			case QAM_16:	oss_data << "&mtype=16qam"; break;
			case QAM_32:	oss_data << "&mtype=32qam"; break;
			case QAM_64:	oss_data << "&mtype=64qam"; break;
			case QAM_128:	oss_data << "&mtype=128qam"; break;
			case QAM_256:	oss_data << "&mtype=256qam"; break;
			default:		break;
		}

		/* symbol rate */
		oss_data << "&sr=" << m_symrate;
	}
	else // (m_fe_type == FE_TYPE_TERRESTRIAL)
	{
		/* frequency */
		if (m_frequency%10)
			oss_data << "&freq=" << m_frequency/10 << '.' << m_frequency%10;

		else
			oss_data << "&freq=" << m_frequency/10;

		/* bandwidth */
		switch (m_bandwidth)
		{
			case 5000000:	oss_data << "&bw=5"; break;
			case 6000000:	oss_data << "&bw=6"; break;
			case 7000000:	oss_data << "&bw=7"; break;
			case 8000000:	oss_data << "&bw=8"; break;
			case 10000000:	oss_data << "&bw=10"; break;
			case 1712000:	oss_data << "&bw=1.712"; break;
			default:	break;
		}

		/* modulation system */
		switch (m_msys)
		{
			case SYS_DVBT: 	oss_data << "&msys=dvbt"; break;
			case SYS_DVBT2: oss_data << "&msys=dvbt2"; break;
			default: 		oss_data << "&msys=dvbt"; break;
		}

		/* transmission mode */
		switch (m_transmode)
		{
			case TRANSMISSION_MODE_2K:	oss_data << "&tmode=2k"; break;
			case TRANSMISSION_MODE_8K:	oss_data << "&tmode=8k"; break;
			case TRANSMISSION_MODE_4K:	oss_data << "&tmode=4k"; break;
			case TRANSMISSION_MODE_1K:	oss_data << "&tmode=1k"; break;
			case TRANSMISSION_MODE_16K:	oss_data << "&tmode=16k"; break;
			case TRANSMISSION_MODE_32K:	oss_data << "&tmode=32k"; break;
			default:	break;
		}

		/* modulation type */
		switch (m_mtype)
		{
			case QPSK:		oss_data << "&mtype=qpsk"; break;
			case QAM_16:	oss_data << "&mtype=16qam"; break;
			case QAM_64:	oss_data << "&mtype=64qam"; break;
			case QAM_256:	oss_data << "&mtype=256qam"; break;
			default:		break;
		}

		/* guard interval */
		switch (m_guard_interval)
		{
			case GUARD_INTERVAL_1_4:	oss_data << "&gi=14"; break;
			case GUARD_INTERVAL_1_8:	oss_data << "&gi=18"; break;
			case GUARD_INTERVAL_1_16:	oss_data << "&gi=116"; break;
			case GUARD_INTERVAL_1_32:	oss_data << "&gi=132"; break;
			case GUARD_INTERVAL_1_128:	oss_data << "&gi=1128"; break;
			case GUARD_INTERVAL_19_128:	oss_data << "&gi=19128"; break;
			case GUARD_INTERVAL_19_256:	oss_data << "&gi=19256"; break;
			default:	break;
		}

		/* fec inner */
		switch (m_fec)
		{
			case FEC_1_2:	oss_data << "&fec=12"; break;
			case FEC_3_5:	oss_data << "&fec=35"; break;
			case FEC_2_3:	oss_data << "&fec=23"; break;
			case FEC_3_4:	oss_data << "&fec=34"; break;
			case FEC_4_5:	oss_data << "&fec=45"; break;
			case FEC_5_6:	oss_data << "&fec=56"; break;
			case FEC_7_8:	oss_data << "&fec=78"; break;
			default:	break;
		}

		if (m_msys == SYS_DVBT2)
		{
			if ((unsigned int)m_plpid != NO_STREAM_ID_FILTER) {
				/* plp id */
				oss_data << "&plp=" << m_plpid;
			}

			/* t2 system id */
			/* siso / miso */
		}
	}

	/* 
	src=1&freq=10202&pol=v&msys=dvbs&sr=27500&fec=34&pids=0,16,25,104
	src=1&freq=11538&pol=v&ro=0.35&msys=dvbs&mtype=qpsk&plts=off&sr=22000&fec=56&pids=0,611,621,631
	*/

	DEBUG(MSG_MAIN, "TUNE DATA : \n%s\n", oss_data.str().c_str());

	return oss_data.str();
}

std::string satipConfig::getSetupData()
{
	std::string data;
	std::ostringstream oss_data;

	if (m_status == CONFIG_STATUS_CHANNEL_CHANGED)
	{
		oss_data << getTuningData();
		m_status = CONFIG_STATUS_CHANNEL_STABLE;
	}

	/* SETUP sends the complete list, it defines what the server knows */
	std::set<int> pids;
	collectActivePids(pids);
	addCaPids(pids);
	commitPidStates();

	if (m_psi)
	{
		std::set<int> kernel;
		collectActivePids(kernel);
		INFO(MSG_CA, "SETUP pids : %s (kernel : %s)\n",
			joinNumbers(pids).c_str(), joinNumbers(kernel).c_str());
	}

	m_requested_pids = pids;

	if (!pids.empty())
	{
		oss_data << "&pids=" << joinNumbers(pids);
	}
	else
	{
		oss_data << "&pids=none";
	}

	updatePidStatus();

	data = oss_data.str();
	if (!data.empty())
	{
		if(data[0] == '&')
			data.erase(data.begin());

		data.insert(data.begin(), '?');
	}

	/* 
	src=1&freq=10202&pol=v&msys=dvbs&sr=27500&fec=34&pids=0,16,25,104
	*/

	return data;
}

std::string satipConfig::getPlayData()
{
	std::string data;
	std::ostringstream oss_data;

	if (m_status == CONFIG_STATUS_CHANNEL_CHANGED)
	{
		oss_data << getTuningData();
		m_status = CONFIG_STATUS_CHANNEL_STABLE;
		m_requested_pids.clear();
	}

	if (getPidStatus() == CONFIG_STATUS_PID_CHANGED)
	{
		/*
		 * Diff against what the server has: a pid can be wanted by the kernel
		 * and by the psi parser at once, and one side dropping it must not
		 * remove it while the other still needs it.
		 */
		std::set<int> pids;
		collectActivePids(pids);
		addCaPids(pids);
		commitPidStates();

		std::set<int> addpids, delpids;
		std::set<int>::iterator it;

		for (it = pids.begin(); it != pids.end(); ++it)
		{
			if (m_requested_pids.find(*it) == m_requested_pids.end())
				addpids.insert(*it);
		}

		for (it = m_requested_pids.begin(); it != m_requested_pids.end(); ++it)
		{
			if (pids.find(*it) == pids.end())
				delpids.insert(*it);
		}

		if (m_psi && (!addpids.empty() || !delpids.empty()))
		{
			INFO(MSG_CA, "PLAY addpids : %s, delpids : %s (now requested : %s)\n",
				addpids.empty() ? "-" : joinNumbers(addpids).c_str(),
				delpids.empty() ? "-" : joinNumbers(delpids).c_str(),
				joinNumbers(pids).c_str());
		}

		m_requested_pids = pids;

		if (!addpids.empty())
		{
			oss_data << "&addpids=" << joinNumbers(addpids);
		}

		if (!delpids.empty())
		{
			oss_data << "&delpids=" << joinNumbers(delpids);
		}

		updatePidStatus();
	}

	data = oss_data.str();
	if (!data.empty())
	{
		if(data[0] == '&')
			data.erase(data.begin());

		data.insert(data.begin(), '?');
	}

	/*
	?src=1&freq=11538&pol=v&ro=0.35&msys=dvbs&mtype=qpsk&plts=off&sr=22000&fec=56&pids=0,611,621,631
	*/

	return data;
}



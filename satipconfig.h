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

#ifndef _SATIPCONFIG_H_
#define _SATIPCONFIG_H_

#include <string>

#include "config.h"

/* the base class parameters as SAT>IP RTSP query strings */
class satipConfig : public tunerConfig
{
public:
	satipConfig(int fe_type, vtunerOpt* settings): tunerConfig(fe_type, settings) {}

	std::string getSetupData();
	std::string getPlayData();

private:
	std::string getTuningData();
};

#endif /* _SATIPCONFIG_H_ */

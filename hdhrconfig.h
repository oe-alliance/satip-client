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

#ifndef _HDHRCONFIG_H_
#define _HDHRCONFIG_H_

#include <string>

#include "config.h"

/* the tuning parameters of the base class, rendered the way the hdhomerun
   control protocol wants them */
class hdhrConfig : public tunerConfig
{
public:
	hdhrConfig(int fe_type, vtunerOpt* settings): tunerConfig(fe_type, settings) {}

	/* "<modulation>:<frequency in Hz>", e.g. "t7:177500000" */
	std::string getChannelString();

	/* "0x0000-0x1FFF", or the pids the kernel asked for */
	std::string getFilterString();

	/* the channelmap to configure before tuning, "" when none is wanted */
	std::string getChannelmap();

	/* path of the http stream, the alternative to the udp target */
	std::string getHttpPath();

	/* acknowledge once the device took the setting */
	void channelApplied();
	void pidsApplied();

private:
	const char* terrestrialModulation();
};

#endif /* _HDHRCONFIG_H_ */

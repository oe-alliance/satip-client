/*
 * satip: signal status of a tuner backend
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

#ifndef _TUNERSTATUS_H_
#define _TUNERSTATUS_H_

/* what a backend knows about the signal, answered towards the vtuner */
class tunerStatus
{
public:
	virtual ~tunerStatus() {}

	virtual bool hasLock() = 0;

	/* both 0..65535, the range the dvb api expects */
	virtual int getSignalStrength() = 0;
	virtual int getSignalQuality() = 0;

	/* drop the current values, a new tune is starting */
	virtual void unset() = 0;
};

#endif /* _TUNERSTATUS_H_ */

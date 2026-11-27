#include <time.h>
#include <extplayer.h>
#include <cJSON/cJSON.h>
#include <error.h>

void PlayerApp::handleJsonStr(const std::string& data)
{
	eLog(5, "PlayerApp::handleJsonStr: %s", data.c_str());
	cJSON *json = cJSON_Parse(data.c_str());
	if (!json)
	{
		eDebug("Error before: [%s]", cJSON_GetErrorPtr());
		return;
	}
	handleJsonOutput(json);
	cJSON_Delete(json);
}
void PlayerApp::handleOutput(const std::string& mydata)
{
	//FIXME
	std::size_t pos = 0;
	std::size_t startpos = 0;

	while((pos = mydata.find('\n', pos)) != std::string::npos)
	{
		if (truncated)
		{
			if (mydata[pos-1] != '}')
			{
				jsonstr = "";
				truncated = 0;
				return;
			}
			handleJsonStr(jsonstr + mydata.substr(startpos, pos - startpos));
			jsonstr = "";
			truncated = 0;
		}
		else
		{
			if (mydata[0] != '{')
			{
				jsonstr = "";
				truncated = 0;
				return;
			}
			handleJsonStr(mydata.substr(startpos, pos - startpos));
			jsonstr = "";
			truncated = 0;
		}
		pos+=1;
		startpos = pos;
	}
	if (startpos != std::string::npos && startpos != mydata.length())
	{
		//std::cout << "remains: " << mydata.length()-startpos;
		if (mydata[mydata.length()-1] == '}')
		{
			handleJsonStr(mydata.substr(startpos, mydata.length() - pos));
			truncated = 0;
		}
		else
		{
			truncated = 1;
			jsonstr = mydata.substr(startpos);
		}
	}
}

void PlayerApp::stderrAvail(const char *data)
{
	std::string mydata(data);
	eLog(5, "PlayerApp::stderrAvail: %s", mydata.c_str());
	if (parseOutput == STD_ERROR)
	{
		handleOutput(mydata);
	}
}

void PlayerApp::stdoutAvail(const char *data)
{
	std::string mydata(data);
	eLog(5, "PlayerApp::stdoutAvail: %s", mydata.c_str());
	if (parseOutput == STD_OUTPUT)
	{
		handleOutput(mydata);
	}
}

void PlayerApp::appClosed(int retval)
{
	eDebug("[DIAG] PlayerApp::appClosed ENTRY - retval=%d", retval);
	handleProcessStopped(retval);
}

int PlayerApp::processStart(eMainloop *context)
{
	eDebug("[DIAG] PlayerApp::processStart ENTRY");
	console = new eConsoleContainer();
	CONNECT(console->appClosed, PlayerApp::appClosed);
	CONNECT(console->stdoutAvail, PlayerApp::stdoutAvail);
	CONNECT(console->stderrAvail, PlayerApp::stderrAvail);
	const std::vector<std::string> args = buildCommand();
	eDebugNoNewLine("PlayerApp::processStart: ");
	char **cargs = (char **) malloc(sizeof(char *) * args.size()+1);
	for (size_t i=0; i <= args.size(); i++)
	{
		// execvp needs args array terminated with NULL
		if (i == args.size())
		{
			cargs[i] = NULL;
			eDebugNoNewLine("\n");
		}
		else
		{
			cargs[i] = strdup(args[i].c_str());
			if (i != 0 && cargs[i][0] != '-')
				eDebugNoNewLine("\"%s\" ", cargs[i]);
			else
				eDebugNoNewLine("%s ", cargs[i]);
		}
	}
	int ret = console->execute(context, cargs[0], cargs);
	for (size_t i=0; i < args.size(); i++)
		free(cargs[i]);
	free(cargs);
	return ret;
}

int PlayerApp::processSend(const std::string& data)
{
	if (console && console->running())
	{
		eLog(5, "sending command \"%s\" ", data.c_str());
		eDebug("[DIAG] PlayerApp::processSend - sending \"%s\" (running=1)", data.c_str());
		console->write(data.c_str(), data.length());
		return 0;
	}
	eDebug("[DIAG] PlayerApp::processSend - REFUSED \"%s\" (console_set=%d running=%d)",
		data.c_str(), (int)(console != NULL), console ? console->running() : -1);
	return -1;
}

void PlayerApp::processKill()
{
	eDebug("[DIAG] PlayerApp::processKill ENTRY (console_set=%d running=%d)",
		(int)(console != NULL), console ? console->running() : -1);
	if (console && console->running())
	{
		console->sendCtrlC();
	}
}

void PlayerApp::processForceKill()
{
	if (console && console->running())
	{
		console->sendKill();
	}
}

bool PlayerApp::processRunning()
{
	return console ? console->running() : false;
}


void WaitThread::thread()
{
	hasStarted();
	pthread_mutex_lock(&mutex);
	if (!waitForUpdate)
	{
		eDebug("WaitThread - not waiting");
		goto unlock;
	}
	struct timespec ts;
	if (clock_gettime(CLOCK_REALTIME, &ts) == -1)
	{
		perror("WaitThread - cannot get clock:");
		goto unlock;
	}
	ts.tv_sec += timeout / 1000;
	ts.tv_nsec += (timeout % 1000) * 1000000;
	eDebug("WaitThread - waiting for %ldms", timeout);
	if (pthread_cond_timedwait(&cond, &mutex, &ts) == ETIMEDOUT)
	{
		eDebug("WaitThread - timed out");
		waitForUpdate = false;
		timedOut = true;
		goto unlock;
	}
	eDebug("WaitThread - in time\n");
unlock:
	pthread_mutex_unlock(&mutex);
}


void PlayerBackend::sendMessage(const Message& m, int timeout)
{
	if (timeout > 0)
	{
		mWaitForUpdate = true;
		WaitThread t(mWaitMutex, mWaitCond, mWaitForUpdate, timeout);
		t.run();
		mMessageThread.send(m);
		t.kill();
	}
	else
	{
		mWaitForUpdate = false;
		mMessageThread.send(m);
	}
}

void PlayerBackend::recvMessage()
{
	pthread_mutex_lock(&mWaitMutex);
	if (mWaitForUpdate)
	{
		mWaitForUpdate = false;
		pthread_cond_signal(&mWaitCond);
	}
	pthread_mutex_unlock(&mWaitMutex);
}

void PlayerBackend::_updatePosition()
{
	pPlayer->sendUpdatePosition();

	/* Piggyback on the existing position timer to periodically re-check the
	 * current audio track's live channel count, so a format change mid-
	 * stream (e.g. an ad break swapping 5.1 program audio for 2.0 stereo)
	 * is actually noticed - see recvAudioTrackCurrent(). Throttled well
	 * below the 100ms position-update rate: this only needs to catch a
	 * change within a couple of seconds, not every tick. */
	if (++mAudioChannelsCheckCounter >= 20)
	{
		mAudioChannelsCheckCounter = 0;
		eDebug("[DIAG] PlayerBackend::_updatePosition - sending periodic ac poll");
		pPlayer->sendUpdateAudioTrackCurrent();
	}

	/* byte counters for the live bitrate once a second, as the bitrate
	 * converter polls it; a player without them does not answer */
	if (++mBitrateCheckCounter >= 10)
	{
		mBitrateCheckCounter = 0;
		pPlayer->sendUpdateBitrate();
	}
}

static int64_t monotonicMs()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* kbit/s between two readings of a counter that wraps at 2^32 */
static int bitrateKbps(int64_t bytes, int64_t lastBytes, int64_t ms)
{
	if (bytes < 0)
		return -1;	// no such track
	if (lastBytes < 0)
		return 0;	// counting has just started
	return (int)((((uint64_t)bytes - (uint64_t)lastBytes) & 0xffffffffULL) * 8 / ms);
}

void PlayerBackend::recvBitrate(int64_t videoBytes, int64_t audioBytes)
{
	const int64_t now = monotonicMs();
	if (mBitrateLastMs)
	{
		const int64_t ms = now - mBitrateLastMs;
		if (ms < 500)
			return;
		mVideoKbps = bitrateKbps(videoBytes, mBitrateLastVideoBytes, ms);
		mAudioKbps = bitrateKbps(audioBytes, mBitrateLastAudioBytes, ms);
	}
	mBitrateLastMs = now;
	mBitrateLastVideoBytes = videoBytes;
	mBitrateLastAudioBytes = audioBytes;
}

int PlayerBackend::start(const std::string& path, const std::map<std::string,std::string>& headers)
{
	pPlayer->setPath(path);
	pPlayer->setHttpHeaders(headers);
	// start player only when mainloop in player thread has started
	mMessageThread.send(Message(Message::tStart));
	run();
	return 0;
}
int PlayerBackend::stop()
{
	if (mThreadRunning)
	{
		// wait 10 seconds for normal exit if timed out then kill process
		mWaitForStop = true;
		WaitThread t(mWaitForStopMutex, mWaitForStopCond, mWaitForStop, 3000);
		t.run();
		mMessageThread.send(Message(Message::tStop));
		t.kill();
		if (t.isTimedOut())
		{
			/* the join in kill() blocks the main loop until the app ends,
			 * a SIGKILL follows when it ignores SIGINT */
			mWaitForStop = true;
			WaitThread t2(mWaitForStopMutex, mWaitForStopCond, mWaitForStop, 2000);
			t2.run();
			mMessageThread.send(Message(Message::tKill));
			t2.kill();
			if (t2.isTimedOut())
			{
				mMessageThread.send(Message(Message::tForceKill));
			}
		}
	}
	kill();
	return 0;
}

int PlayerBackend::pause()
{
	if (!playbackStarted)
		return -1;
	mMessageThread.send(Message(Message::tPause));
	return 0;
}

int PlayerBackend::fastForward(int speed)
{
	if (!playbackStarted || !pPlayer->canWind())
		return -1;
	mMessageThread.send(Message(Message::tFastForward, speed));
	return 0;
}

int PlayerBackend::resume()
{
	if (!playbackStarted)
		return -1;
	mMessageThread.send(Message(Message::tResume));
	return 0;
}

int PlayerBackend::seekTo(int seconds)
{
	if (!playbackStarted)
		return -1;
	mMessageThread.send(Message(Message::tSeekTo, seconds));
	return 0;
}

int PlayerBackend::seekRelative(int seconds)
{
	if (!playbackStarted)
		return -1;
	mMessageThread.send(Message(Message::tSeekRelative, seconds));
	return 0;
}

int PlayerBackend::getPlayPosition(int& mseconds)
{
	if (!playbackStarted)
	{
		return -1;
	}
	if (!mPositionInMs)
	{
		//mMessageThread.send(Message(Message::tGetPosition));
		return -2;
	}
	mseconds = mPositionInMs;
	return 0;
}

int PlayerBackend::getLength(int& mseconds)
{
	if (!playbackStarted)
	{
		return -1;
	}
	if (!mLengthInMs)
	{
		mMessageThread.send(Message(Message::tGetLength));
		return -2;
	}
	mseconds = mLengthInMs;
	return 0;
}

int PlayerBackend::getErrorMessage(errorMessage& error)
{
	if (!playbackStarted || !pErrorMessage)
	{
		return -1;
	}
	error = *pErrorMessage;
	return 0;
}

int PlayerBackend::audioGetNumberOfTracks(int timeout)
{
	if (!mWaitForUpdate)
	{
		Message m (Message::tAudioList);
		sendMessage(m, timeout);
	}
	return mAudioStreams.size();
}

int PlayerBackend::audioGetCurrentTrackNum()
{
	int trackNum = 0, j=0;
	int trackId = pCurrentAudio ? pCurrentAudio->id : 0;
	for (std::vector<audioStream>::const_iterator i(mAudioStreams.begin()); i!=mAudioStreams.end(); i++, j++)
	{
		if (trackId == i->id)
		{
			trackNum = j;
			break;
		}
	}
	return trackNum;
}

int PlayerBackend::audioSelectTrack(int trackNum)
{
	if (trackNum >= 0 && trackNum < (int) mAudioStreams.size())
	{
		eDebug("[DIAG] PlayerBackend::audioSelectTrack ENTRY - trackNum=%d id=%d", trackNum, mAudioStreams[trackNum].id);
		mMessageThread.send(Message(Message::tAudioSelect, mAudioStreams[trackNum].id));
		return 0;
	}
	return -1;
}

int PlayerBackend::audioGetTrackInfo(audioStream& trackInfo, int trackNum)
{
	if (trackNum >= 0 && trackNum < (int) mAudioStreams.size())
	{
		trackInfo = mAudioStreams[trackNum];
		return 0;
	}
	return -1;
}

int PlayerBackend::subtitleGetNumberOfTracks(int timeout)
{
	if (!mWaitForUpdate)
	{
		Message m(Message::tSubtitleList);
		sendMessage(m, timeout);
	}
	return mSubtitleStreams.size();
}

int PlayerBackend::subtitleGetCurrentTrackNum()
{
	int trackNum = 0, j=0;
	int trackId = pCurrentSubtitle ? pCurrentSubtitle->id : 0;
	for (std::vector<subtitleStream>::const_iterator i(mSubtitleStreams.begin()); i!=mSubtitleStreams.end(); i++, j++)
	{
		if (trackId == i->id)
		{
			trackNum = j;
			break;
		}
	}
	return trackNum;
}

int PlayerBackend::subtitleSelectTrack(int trackNum)
{
	if (trackNum >= 0 && trackNum < (int) mSubtitleStreams.size())
	{
		mMessageThread.send(Message(Message::tSubtitleSelect, mSubtitleStreams[trackNum].id));
		return 0;
	}
	return -1;
}

int PlayerBackend::subtitleGetTrackInfo(subtitleStream& trackInfo, int trackNum)
{
	if (trackNum >= 0 && trackNum < (int) mSubtitleStreams.size())
	{
		trackInfo = mSubtitleStreams[trackNum];
		return 0;
	}
	return -1;
}

int PlayerBackend::videoGetTrackInfo(videoStream& trackInfo, int trackNum)
{
	if (pCurrentVideo == NULL)
		return -1;
	trackInfo = *pCurrentVideo;
	return 0;
}


void PlayerBackend::gotMessage(const PlayerBackend::Message& message)
{
	switch (message.type)
	{
		case Message::tStart:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tStart");
			if (pPlayer->start(this) < 0)
			{
				quit(0);
				mMessageMain.send(Message(Message::stop));
			}
			else
			{
				mTimer = eTimer::create(this);
				CONNECT(mTimer->timeout, PlayerBackend::_updatePosition);
			}
			break;
		case Message::tStop:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tStop");
			mTimer->stop();
			pPlayer->sendStop();
			break;
		case Message::tKill:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tKill");
			pPlayer->sendForceStop();
			break;
		case Message::tForceKill:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tForceKill");
			pPlayer->sendKill();
			break;
		case Message::tPause:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tPause");
			pPlayer->sendPause();
			break;
		case Message::tResume:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tUnpause");
			pPlayer->sendResume();
			break;
		case Message::tFastForward:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tFastForward");
			pPlayer->sendFastForward(message.dataInt);
			break;
		case Message::tSeekTo:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tSeekTo");
			pPlayer->sendSeekTo(message.dataInt);
			break;
		case Message::tSeekRelative:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tSeekRelative");
			pPlayer->sendSeekRelative(message.dataInt);
			break;
		case Message::tAudioSelect:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tAudioSelect");
			pPlayer->sendAudioSelectTrack(message.dataInt);
			break;
		case Message::tAudioList:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tAudioList");
			pPlayer->sendUpdateAudioTracksList();
			break;
		case Message::tSubtitleSelect:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tSubtitleSelect");
			pPlayer->sendSubtitleSelectTrack(message.dataInt);
			break;
		case Message::tSubtitleList:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tSubtitleList");
			pPlayer->sendUpdateSubtitleTracksList();
			break;
		case Message::tGetLength:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - tGetLength");
			pPlayer->sendUpdateLength();
			break;
		case Message::start:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - start");
			gotPlayerMessage(PlayerMessage::start);
			break;
		case Message::stop:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - stop");
			gotPlayerMessage(PlayerMessage::stop);
			break;
		case Message::pause:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - pause");
			gotPlayerMessage(PlayerMessage::pause);
			break;
		case Message::resume:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - resume");
			gotPlayerMessage(PlayerMessage::resume);
			break;
		case Message::audioChannelsChanged:
			eDebug("PlayerBackend::gotMessage - audioChannelsChanged");
			gotPlayerMessage(PlayerMessage::audioChannelsChanged);
			break;
		case Message::videoSizeChanged:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - videoSizeChanged");
			gotPlayerMessage(PlayerMessage::videoSizeChanged);
			break;
		case Message::videoFramerateChanged:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - videoFramerateChanged");
			gotPlayerMessage(PlayerMessage::videoFramerateChanged);
			break;
		case Message::videoProgressiveChanged:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - videoProgressiveChanged");
			gotPlayerMessage(PlayerMessage::videoProgressiveChanged);
			break;
		case Message::videoHdrChanged:
			eDebug("PlayerBackend::gotMessage - videoHdrChanged");
			gotPlayerMessage(PlayerMessage::videoHdrChanged);
			break;
		case Message::audioSelect:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - audioSelect");
			break;
		case Message::audioList:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - audioList");
			gotPlayerMessage(PlayerMessage::audioTracksAvailable);
			break;
		case Message::error:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - error");
			gotPlayerMessage(PlayerMessage::error);
			break;
		case Message::windStart:
			gotPlayerMessage(PlayerMessage::windStart);
			break;
		case Message::windEnd:
			gotPlayerMessage(PlayerMessage::windEnd);
			break;
		case Message::subtitleAvailable:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - subtitleAvailable");
			gotPlayerMessage(PlayerMessage::subtitleAvailable);
			break;
		default:
			if(mDebug)
				eDebug("PlayerBackend::gotMessage - unhandled message");
			break;
	}
}

void PlayerBackend::thread()
{
	mThreadRunning = true;
	hasStarted();
	runLoop();
}

void PlayerBackend::thread_finished()
{
	if(mDebug)
		eDebug("PlayerBackend::thread_finished");
	mThreadRunning = false;
}

void PlayerBackend::recvStarted(int status)
{
	if(mDebug)
		eDebug("PlayerBackend::recvStart - status = %d", status);
	if (playbackStarted || status)
		return;
	playbackStarted = true;
	mTimer->start(mTimerDelay, false);
	mMessageMain.send(Message(Message::start));
}

void PlayerBackend::recvStopped(int retval)
{
	eDebug("[DIAG] PlayerBackend::recvStopped ENTRY - retval=%d", retval);
	pthread_mutex_lock(&mWaitForStopMutex);
	if (mWaitForStop)
	{
		mWaitForStop = false;
		pthread_cond_signal(&mWaitForStopCond);
	}
	pthread_mutex_unlock(&mWaitForStopMutex);
	if(mDebug)
		eDebug("PlayerBackend::recvStopped - retval = %d", retval);
		eDebug("[DIAG] PlayerBackend::recvStopped - calling quit(0)");
	quit(0);
	eDebug("[DIAG] PlayerBackend::recvStopped - sending Message::stop");
	mMessageMain.send(Message(Message::stop));
}

void PlayerBackend::recvPaused(int status)
{
	if(mDebug)
		eDebug("PlayerBackend::recvPause - status = %d", status);
	if (!status)
	{
		mTimer->stop();
		mMessageMain.send(Message(Message::pause));
	}
}

void PlayerBackend::recvResumed(int status)
{
	if(mDebug)
		eDebug("PlayerBackend::recvResume - status = %d", status);
	if (!status)
	{
		mTimer->start(mTimerDelay, false);
		mMessageMain.send(Message(Message::resume));
	}
}

static bool isDolbyDigitalPlusLabel(const std::string& description)
{
	return description == "Dolby Atmos" || description == "Dolby Digital +";
}

void PlayerBackend::recvAudioTracksList(int status, std::vector<audioStream>& streams)
{
	if(!status)
	{
		mAudioStreams = streams;
		/* The track list is cached by the player and reflects the open-time
		 * snapshot; re-apply the live Atmos/DD+ label learned from "ac". */
		for (std::vector<audioStream>::iterator i(mAudioStreams.begin()); i != mAudioStreams.end(); ++i)
		{
			std::map<int, std::string>::const_iterator o(mAudioDescOverride.find(i->id));
			if (o != mAudioDescOverride.end() && isDolbyDigitalPlusLabel(i->description))
				i->description = o->second;
		}
		mMessageMain.send(Message(Message::audioList));
	}
	recvMessage();
}

void PlayerBackend::recvAudioTrackCurrent(int status, audioStream& stream)
{
	if(mDebug)
		eDebug("PlayerBackend::recvAudioTrackCurrent - status = %d id=%d channels=%d mAudioStreams.size()=%zu",
		status, stream.id, stream.channels, mAudioStreams.size());
	if(!status)
	{
		audioStream prev;
		if (pCurrentAudio != NULL)
		{
			prev = *pCurrentAudio;
			delete pCurrentAudio;
			pCurrentAudio = NULL;
		}
		pCurrentAudio = new audioStream(stream);

		/* The container's initial stream probe doesn't track mid-stream
		 * channel-layout changes (e.g. an ad break swapping 5.1 program
		 * audio for 2.0 stereo on the same track) - exteplayer3 now keeps
		 * the underlying track's channel count live from actually decoded
		 * frames, so a fresh "ac" query here can genuinely differ from
		 * what mAudioStreams was populated with at open time. Keep that
		 * cache in sync too, since getTrackInfo()/audioGetTrackInfo() read
		 * from mAudioStreams, not from pCurrentAudio directly. */
		if (stream.channels > 0 && prev.channels != stream.channels)
		{
			eDebug("PlayerBackend::recvAudioTrackCurrent - channels changed %d -> %d, searching mAudioStreams for id=%d",
				prev.channels, stream.channels, stream.id);
			bool found = false;
			for (std::vector<audioStream>::iterator i(mAudioStreams.begin()); i != mAudioStreams.end(); ++i)
			{
				if (i->id == stream.id)
				{
					found = true;
					i->channels = stream.channels;
					break;
				}
			}
			eDebug("PlayerBackend::recvAudioTrackCurrent - found=%d, sending audioChannelsChanged", (int)found);
			mMessageMain.send(Message(Message::audioChannelsChanged));
		}

		/* exteplayer3 now detects Dolby Atmos (JOC) live from the E-AC-3
		 * packets, so the "Dolby Digital +" / "Dolby Atmos" label can change
		 * mid-stream (ad break, programme change) or differ from the label
		 * captured when the stream was opened. Mirror it into mAudioStreams,
		 * which is what the infobar/track list read. */
		if (isDolbyDigitalPlusLabel(stream.description))
		{
			bool labelChanged = false;
			mAudioDescOverride[stream.id] = stream.description;
			for (std::vector<audioStream>::iterator i(mAudioStreams.begin()); i != mAudioStreams.end(); ++i)
			{
				if (i->id == stream.id)
				{
					if (isDolbyDigitalPlusLabel(i->description) && i->description != stream.description)
					{
						eDebug("PlayerBackend::recvAudioTrackCurrent - audio label changed '%s' -> '%s' for id=%d",
							i->description.c_str(), stream.description.c_str(), stream.id);
						i->description = stream.description;
						labelChanged = true;
					}
					break;
				}
			}
			if (labelChanged)
				mMessageMain.send(Message(Message::audioChannelsChanged));
		}
	}
}

void PlayerBackend::recvAudioTrackSelected(int status, int trackId)
{
	if(mDebug)
		eDebug("PlayerBackend::recvAudioTrackSelected - status = %d, trackId = %d", status, trackId);
	if (!status)
	{
		for (std::vector<audioStream>::const_iterator i(mAudioStreams.begin()); i!=mAudioStreams.end(); i++)
		{
			if (trackId == i->id)
			{
				if (pCurrentAudio != NULL)
				{
					delete pCurrentAudio;
					pCurrentAudio = NULL;
				}
				pCurrentAudio = new audioStream(*i);
				break;
			}
		}
	}
}

void PlayerBackend::recvSubtitleTracksList(int status, std::vector<subtitleStream>& streams)
{
	if(!status)
		mSubtitleStreams = streams;
	recvMessage();
}

void PlayerBackend::recvSubtitleTrackCurrent(int status, subtitleStream& stream)
{
	if(mDebug)
		eDebug("PlayerBackend::recvSubtitleTrackCurrent - status = %d", status);
	if(!status)
	{
		if (pCurrentSubtitle != NULL)
		{
			delete pCurrentSubtitle;
			pCurrentSubtitle = NULL;
		}
		pCurrentSubtitle = new subtitleStream(stream);
	}
}

void PlayerBackend::recvSubtitleTrackSelected(int status, int trackId)
{
	if(mDebug)
		eDebug("PlayerBackend::recvSubtitleTrackSelected - status = %d, trackId = %d", status, trackId);
	if (!status)
	{
		for (std::vector<subtitleStream>::const_iterator i(mSubtitleStreams.begin()); i!=mSubtitleStreams.end(); i++)
		{
			if (trackId == i->id)
			{
				if (pCurrentSubtitle != NULL)
				{
					delete pCurrentSubtitle;
					pCurrentSubtitle = NULL;
				}
				pCurrentSubtitle = new subtitleStream(*i);
				break;
			}
		}
	}
}

void PlayerBackend::recvVideoTrackCurrent(int status, videoStream& stream)
{
	if(mDebug)
		eDebug("PlayerBackend::recvVideoTrackCurrent - status = %d", status);
	if (!status)
	{
		videoStream prev;
		if (pCurrentVideo != NULL)
		{
			prev = *pCurrentVideo;
			delete pCurrentVideo;
			pCurrentVideo = NULL;
		}
		pCurrentVideo = new videoStream(stream);
		if (stream.progressive >= 0 && prev.progressive != stream.progressive)
			mMessageMain.send(Message(Message::videoProgressiveChanged));
		if (stream.hdr_type >= 0 && prev.hdr_type != stream.hdr_type)
			mMessageMain.send(Message(Message::videoHdrChanged));
		if (stream.framerate > 0 && prev.framerate != stream.framerate)
			mMessageMain.send(Message(Message::videoFramerateChanged));
		if ((stream.width > 0 && prev.width != stream.width) || (stream.height > 0 && prev.height != stream.height))
			mMessageMain.send(Message(Message::videoSizeChanged));
	}
}

void PlayerBackend::recvSubtitleMessage(subtitleMessage& sub)
{
	eSingleLocker s(mSubLock);
	mSubtitles.push(sub);
	mMessageMain.send(Message(Message::subtitleAvailable));
}

int PlayerBackend::getSubtitles(std::queue< subtitleMessage >& subtitles)
{
	eSingleLocker s(mSubLock);
	if (mSubtitles.empty())
	{
		return -1;
	}
	while (!mSubtitles.empty())
	{
		subtitles.push(mSubtitles.front());
		mSubtitles.pop();
	}
	return 0;
}

#pragma once
/* botox csgo-sdk media_player.cpp youtube subtitles fallback ( 12-02 ), 1:1, csgo formatting kept so a sync is a plain diff.
   ONE CHANGE: the https getter comes in ( mediaplayer.cpp HttpsGet, eject closes its request ). no address space gate: x64.
   nlohmann 3.7 vendored from botox ( dependencies/json ). tools/youtube_subs_check.py: fixed cases + live e2e */
#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>
#include "mp_lyrics.h"
#include "../../dependencies/json/json.hpp"

namespace mpy
{
	// body empty = GET, else POST json. "" = failed / not 200
	using https_fn = std::string ( * )( const wchar_t* host, const std::wstring& path, const std::string& body );

	// nlohmann 3.7 json_pointer / value( ) throw on odd shapes: missing or wrong type = null / empty here
	inline const nlohmann::json k_json_null{ };

	inline const nlohmann::json& child( const nlohmann::json& j, const char* key )
	{
		if ( !j.is_object( ) )
			return k_json_null;
		const auto it = j.find( key );
		return it != j.end( ) ? *it : k_json_null;
	}

	inline std::string str_of( const nlohmann::json& j, const char* key )
	{
		const auto& value = child( j, key );
		return value.is_string( ) ? value.get< std::string >( ) : std::string{ };
	}

	/* youtube internal api, no key. tools/youtube_subs_check.py runs the same calls live: when it fails youtube broke a client, swap name / version
	   in fetch_youtube_subs */
	inline std::string youtube_post( const https_fn https_get, const wchar_t* endpoint, nlohmann::json body, nlohmann::json client )
	{
		client[ "hl" ]    = "en";
		body[ "context" ] = { { "client", std::move( client ) } };
		return https_get( L"www.youtube.com", std::wstring( endpoint ) + L"?prettyPrint=false",
		                  body.dump( -1, ' ', false, nlohmann::json::error_handler_t::replace ) );
	}

	// json string literal at text[ at ] == '"' -> decoded, "" on bad input
	inline std::string json_string_at( const std::string& text, const std::size_t at )
	{
		if ( at >= text.size( ) || text[ at ] != '"' )
			return { };

		std::size_t end = at + 1;
		while ( end < text.size( ) && text[ end ] != '"' )
			end += text[ end ] == '\\' ? 2 : 1;
		if ( end >= text.size( ) )
			return { };

		const auto value = nlohmann::json::parse( text.substr( at, end - at + 1 ), nullptr, false );
		return value.is_string( ) ? value.get< std::string >( ) : std::string{ };
	}

	struct video_t {
		std::string m_id, m_title, m_channel;
	};

	/* search reply ~0.6 mb, its json tree several mb of small blocks: scan the text ( botox: csgo's address space often sits critical ).
	   compact reply: "videoRenderer":{"videoId":"..", title + owner runs before the next renderer */
	inline std::vector< video_t > find_videos( const std::string& reply )
	{
		constexpr std::string_view k_renderer = "\"videoRenderer\":{";

		std::vector< video_t > out{ };
		for ( auto at = reply.find( k_renderer ); at != std::string::npos && out.size( ) < 5; ) {
			const auto next  = reply.find( k_renderer, at + k_renderer.size( ) );
			const auto field = [ & ]( const std::string_view key ) {
				const auto hit = reply.find( key, at );
				return hit < next ? json_string_at( reply, hit + key.size( ) ) : std::string{ };
			};

			video_t video{ field( "\"videoId\":" ), field( "\"title\":{\"runs\":[{\"text\":" ), field( "\"ownerText\":{\"runs\":[{\"text\":" ) };
			if ( !video.m_id.empty( ) )
				out.push_back( std::move( video ) );
			at = next;
		}
		return out;
	}

	inline std::vector< mpl::Line > parse_json3( const std::string& body )
	{
		struct cue_t {
			double m_start, m_end;
			std::string m_text;
		};
		std::vector< cue_t > cues{ };

		const auto json    = nlohmann::json::parse( body, nullptr, false ); // own it: child( ) hands back a reference into it
		const auto& events = child( json, "events" );
		if ( !events.is_array( ) )
			return { };

		for ( const auto& event : events ) {
			const auto &start = child( event, "tStartMs" ), &length = child( event, "dDurationMs" ), &segs = child( event, "segs" );
			if ( !start.is_number( ) || !segs.is_array( ) )
				continue;

			std::string text{ };
			for ( const auto& seg : segs )
				text += str_of( seg, "utf8" );

			// ♪ isn't in the hud font, wrapped caption = one row
			for ( std::size_t at; ( at = text.find( "\xE2\x99\xAA" ) ) != std::string::npos; )
				text.erase( at, 3 );
			std::replace( text.begin( ), text.end( ), '\n', ' ' );
			text.erase( 0, text.find_first_not_of( ' ' ) );
			text.erase( text.find_last_not_of( ' ' ) + 1 );

			if ( text.empty( ) || ( text.front( ) == '[' && text.back( ) == ']' ) ) // "[♪♪♪]" / "[Music]" markers
				continue;

			const double from = start.get< double >( );
			cues.push_back( { from, from + ( length.is_number( ) ? length.get< double >( ) : 0.0 ), std::move( text ) } );
		}

		std::stable_sort( cues.begin( ), cues.end( ), [ ]( const auto& a, const auto& b ) { return a.m_start < b.m_start; } );

		// blank row in instrumental gaps, like lrc's empty lines ( short breaths between lines keep the last one )
		std::vector< mpl::Line > out{ };
		for ( std::size_t i = 0; i < cues.size( ); i++ ) {
			out.push_back( { cues[ i ].m_start, cues[ i ].m_text } );
			if ( i + 1 == cues.size( ) || cues[ i + 1 ].m_start > cues[ i ].m_end + 2000.0 )
				out.push_back( { cues[ i ].m_end, std::string{ } } );
		}
		return out;
	}

	/* captionTracks is sorted by language name; dubbed videos list asr per dub ( ar, bn, nl, en ... ). youtube's own pick = the default audio track's
	   captionTrackIndices, first entry = original language. rest after it in list order */
	inline std::vector< std::size_t > caption_order( const nlohmann::json& renderer )
	{
		const auto& tracks = child( renderer, "captionTracks" );
		const std::size_t count = tracks.is_array( ) ? tracks.size( ) : 0;

		std::vector< std::size_t > out{ };
		const auto &audio = child( renderer, "audioTracks" ), &index = child( renderer, "defaultAudioTrackIndex" );
		if ( audio.is_array( ) && index.is_number_unsigned( ) && index.get< std::size_t >( ) < audio.size( ) ) {
			const auto& picks = child( audio[ index.get< std::size_t >( ) ], "captionTrackIndices" );
			if ( picks.is_array( ) )
				for ( const auto& pick : picks )
					if ( pick.is_number_unsigned( ) && pick.get< std::size_t >( ) < count && std::find( out.begin( ), out.end( ), pick.get< std::size_t >( ) ) == out.end( ) )
						out.push_back( pick.get< std::size_t >( ) );
		}

		for ( std::size_t i = 0; i < count; i++ )
			if ( std::find( out.begin( ), out.end( ), i ) == out.end( ) )
				out.push_back( i );
		return out;
	}

	/* media sessions carry title + channel, never the url: search, prefer the exact title + channel hit ( reuploads share titles ), keep only a video
	   within 3 s of the track's length ( other cuts = shifted timing ). uploader subtitles first, auto captions ( asr ) only when allowed */
	inline std::vector< mpl::Line > fetch_youtube_subs( const https_fn https_get, const std::string& title, const std::string& artist, const long long total_ms,
	                                                    const bool allow_auto )
	{
		auto videos = find_videos( youtube_post( https_get, L"/youtubei/v1/search", { { "query", artist.empty( ) ? title : artist + ' ' + title } },
		                                         { { "clientName", "WEB" }, { "clientVersion", "2.20250101.00.00" } } ) );
		std::stable_partition( videos.begin( ), videos.end( ), [ & ]( const video_t& video ) { return video.m_title == title && video.m_channel == artist; } );
		if ( videos.size( ) > 3 )
			videos.resize( 3 );

		for ( const auto& video : videos ) {
			const std::string& id = video.m_id;

			/* bot check is per client + video ( 12-01: ANDROID_VR / TVHTML5 "sign in to confirm you're not a bot", WEB / MWEB need a po token ):
			   first client that plays wins. one client per line, the check script reads them */
			const nlohmann::json k_player_clients[ ] = {
				{ { "clientName", "IOS" }, { "clientVersion", "20.10.4" }, { "deviceMake", "Apple" }, { "deviceModel", "iPhone16,2" }, { "osName", "iPhone" }, { "osVersion", "18.3.2.22D82" } },
				{ { "clientName", "ANDROID" }, { "clientVersion", "20.10.38" }, { "androidSdkVersion", 30 } },
			};

			nlohmann::json player{ };
			for ( const auto& client : k_player_clients ) {
				player = nlohmann::json::parse( youtube_post( https_get, L"/youtubei/v1/player", { { "videoId", id } }, client ), nullptr, false );
				if ( str_of( child( player, "playabilityStatus" ), "status" ) == "OK" )
					break;
			}

			const long long length_ms = std::atoll( str_of( child( player, "videoDetails" ), "lengthSeconds" ).c_str( ) ) * 1000;
			if ( std::llabs( length_ms - total_ms ) > 3000 )
				continue;

			const auto& renderer = child( child( player, "captions" ), "playerCaptionsTracklistRenderer" );
			const auto& tracks   = child( renderer, "captionTracks" );
			const auto order     = caption_order( renderer );

			for ( int pass = 0; pass < ( allow_auto ? 2 : 1 ); pass++ ) {
				for ( const std::size_t at : order ) {
					const auto& track = tracks[ at ];
					std::string url   = str_of( track, "baseUrl" );
					constexpr std::string_view k_host = "https://www.youtube.com";
					if ( ( str_of( track, "kind" ) == "asr" ) != ( pass == 1 ) || url.compare( 0, k_host.size( ), k_host ) != 0 )
						continue;

					// baseUrl carries fmt=srv3 ( xml ): first fmt wins, so swap it
					if ( const auto fmt = url.find( "fmt=srv3" ); fmt != std::string::npos )
						url.replace( fmt, 8, "fmt=json3" );
					else
						url += "&fmt=json3";

					const std::string path = url.substr( k_host.size( ) );
					if ( auto lines = parse_json3( https_get( L"www.youtube.com", std::wstring( path.begin( ), path.end( ) ), { } ) ); !lines.empty( ) )
						return lines;
				}
			}
		}
		return { };
	}
}

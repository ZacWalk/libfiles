// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// The dataset table is libiptcdata's (iptc-tag.c): Copyright (c) 2005 David Moore <dcm@acm.org>,
// LGPL-2.0-or-later.

// Purpose: Reading an IPTC-IIM block: the walk over its datasets, the IIM table that names them, and
// the fields and listing read from them.

#include "libfiles/iptc.h"

#include "iptc_internal.h"
#include "legacy.h"
#include "result_internal.h"
#include "text_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

		enum iptc_record
		{
			IPTC_RECORD_OBJECT_ENV = 1,
			IPTC_RECORD_APP_2 = 2,
			IPTC_RECORD_APP_3 = 3,
			IPTC_RECORD_APP_4 = 4,
			IPTC_RECORD_APP_5 = 5,
			IPTC_RECORD_APP_6 = 6,
			IPTC_RECORD_PREOBJ_DATA = 7,
			IPTC_RECORD_OBJ_DATA = 8,
			IPTC_RECORD_POSTOBJ_DATA = 9
		};

		enum iptc_tag
		{
			IPTC_TAG_MODEL_VERSION = 0,
			/* Begin record 1 tags */
			IPTC_TAG_DESTINATION = 5,
			IPTC_TAG_FILE_FORMAT = 20,
			IPTC_TAG_FILE_VERSION = 22,
			IPTC_TAG_SERVICE_ID = 30,
			IPTC_TAG_ENVELOPE_NUM = 40,
			IPTC_TAG_PRODUCT_ID = 50,
			IPTC_TAG_ENVELOPE_PRIORITY = 60,
			IPTC_TAG_DATE_SENT = 70,
			IPTC_TAG_TIME_SENT = 80,
			IPTC_TAG_CHARACTER_SET = 90,
			IPTC_TAG_UNO = 100,
			IPTC_TAG_ARM_ID = 120,
			IPTC_TAG_ARM_VERSION = 122,
			/* End record 1 tags */
			IPTC_TAG_RECORD_VERSION = 0,
			/* Begin record 2 tags */
			IPTC_TAG_OBJECT_TYPE = 3,
			IPTC_TAG_OBJECT_ATTRIBUTE = 4,
			IPTC_TAG_OBJECT_NAME = 5,
			IPTC_TAG_EDIT_STATUS = 7,
			IPTC_TAG_EDITORIAL_UPDATE = 8,
			IPTC_TAG_URGENCY = 10,
			IPTC_TAG_SUBJECT_REFERENCE = 12,
			IPTC_TAG_CATEGORY = 15,
			IPTC_TAG_SUPPL_CATEGORY = 20,
			IPTC_TAG_FIXTURE_ID = 22,
			IPTC_TAG_KEYWORDS = 25,
			IPTC_TAG_CONTENT_LOC_CODE = 26,
			IPTC_TAG_CONTENT_LOC_NAME = 27,
			IPTC_TAG_RELEASE_DATE = 30,
			IPTC_TAG_RELEASE_TIME = 35,
			IPTC_TAG_EXPIRATION_DATE = 37,
			IPTC_TAG_EXPIRATION_TIME = 38,
			IPTC_TAG_SPECIAL_INSTRUCTIONS = 40,
			IPTC_TAG_ACTION_ADVISED = 42,
			IPTC_TAG_REFERENCE_SERVICE = 45,
			IPTC_TAG_REFERENCE_DATE = 47,
			IPTC_TAG_REFERENCE_NUMBER = 50,
			IPTC_TAG_DATE_CREATED = 55,
			IPTC_TAG_TIME_CREATED = 60,
			IPTC_TAG_DIGITAL_CREATION_DATE = 62,
			IPTC_TAG_DIGITAL_CREATION_TIME = 63,
			IPTC_TAG_ORIGINATING_PROGRAM = 65,
			IPTC_TAG_PROGRAM_VERSION = 70,
			IPTC_TAG_OBJECT_CYCLE = 75,
			IPTC_TAG_BYLINE = 80,
			IPTC_TAG_BYLINE_TITLE = 85,
			IPTC_TAG_CITY = 90,
			IPTC_TAG_SUBLOCATION = 92,
			IPTC_TAG_STATE = 95,
			IPTC_TAG_COUNTRY_CODE = 100,
			IPTC_TAG_COUNTRY_NAME = 101,
			IPTC_TAG_ORIG_TRANS_REF = 103,
			IPTC_TAG_HEADLINE = 105,
			IPTC_TAG_CREDIT = 110,
			IPTC_TAG_SOURCE = 115,
			IPTC_TAG_COPYRIGHT_NOTICE = 116,
			IPTC_TAG_PICASA_UNKNOWN = 117,
			IPTC_TAG_CONTACT = 118,
			IPTC_TAG_FLICKRID = 219,
			IPTC_TAG_CAPTION = 120,
			IPTC_TAG_WRITER_EDITOR = 122,
			IPTC_TAG_RASTERIZED_CAPTION = 125,
			IPTC_TAG_IMAGE_TYPE = 130,
			IPTC_TAG_IMAGE_ORIENTATION = 131,
			IPTC_TAG_LANGUAGE_ID = 135,
			IPTC_TAG_AUDIO_TYPE = 150,
			IPTC_TAG_AUDIO_SAMPLING_RATE = 151,
			IPTC_TAG_AUDIO_SAMPLING_RES = 152,
			IPTC_TAG_AUDIO_DURATION = 153,
			IPTC_TAG_AUDIO_OUTCUE = 154,
			IPTC_TAG_PREVIEW_FORMAT = 200,
			IPTC_TAG_PREVIEW_FORMAT_VER = 201,
			IPTC_TAG_PREVIEW_DATA = 202,
			/* End record 2 tags */
			IPTC_TAG_SIZE_MODE = 10,
			/* Begin record 7 tags */
			IPTC_TAG_MAX_SUBFILE_SIZE = 20,
			IPTC_TAG_SIZE_ANNOUNCED = 90,
			IPTC_TAG_MAX_OBJECT_SIZE = 95,
			/* End record 7 tags */
			IPTC_TAG_SUBFILE = 10,
			/* Record 8 tags */
			IPTC_TAG_CONFIRMED_DATA_SIZE = 10 /* Record 9 tags */
		};

		enum iptc_format
		{
			IPTC_FORMAT_UNKNOWN,
			IPTC_FORMAT_BINARY,
			IPTC_FORMAT_BYTE,
			IPTC_FORMAT_SHORT,
			IPTC_FORMAT_LONG,
			IPTC_FORMAT_STRING,
			IPTC_FORMAT_NUMERIC_STRING,
			IPTC_FORMAT_DATE,
			IPTC_FORMAT_TIME
		};


		enum iptc_mandatory
		{
			IPTC_OPTIONAL = 0,
			IPTC_MANDATORY = 1
		};

		enum iptc_repeatable
		{
			IPTC_NOT_REPEATABLE = 0,
			IPTC_REPEATABLE = 1
		};

		typedef struct lf_iptc_tag_info
		{
			enum iptc_record record;
			enum iptc_tag tag;
			const char* name;
			const char* title;
			const char* description;
			enum iptc_format format;
			enum iptc_mandatory mandatory;
			enum iptc_repeatable repeatable;
			uint32_t minbytes;
			uint32_t maxbytes;
		} lf_iptc_tag_info;

		static const lf_iptc_tag_info iptc_tag_table[] = {
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_MODEL_VERSION,
				"ModelVersion",
				"Model Version",
				"Version of IIM part 1.",
				IPTC_FORMAT_SHORT, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_DESTINATION,
				"Destination",
				"Destination",
				"Routing information.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 1024
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_FILE_FORMAT,
				"FileFormat",
				"File Format",
				"File format of the data described by this metadata.",
				IPTC_FORMAT_SHORT, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_FILE_VERSION,
				"FileVersion",
				"File Version",
				"Version of the file format.",
				IPTC_FORMAT_SHORT, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_SERVICE_ID,
				"ServiceID",
				"Service Identifier",
				"Identifies the provider and product.",
				IPTC_FORMAT_STRING, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 0, 10
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_ENVELOPE_NUM,
				"EnvelopeNum",
				"Envelope Number",
				"A number unique for the date in 1:70 and the service ID in 1:30.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_PRODUCT_ID,
				"ProductID",
				"Product I.D.",
				"Allows a provider to identify subsets of its overall service.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_ENVELOPE_PRIORITY,
				"EnvelopePriority",
				"Envelope Priority",
				"Specifies the envelope handling priority and not the editorial urgency.  '1' for most urgent, '5' for normal, and '8' for least urgent.  '9' is user-defined.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 1, 1
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_DATE_SENT,
				"DateSent",
				"Date Sent",
				"The day the service sent the material.",
				IPTC_FORMAT_DATE, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_TIME_SENT,
				"TimeSent",
				"Time Sent",
				"The time the service sent the material.",
				IPTC_FORMAT_TIME, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 11, 11
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_CHARACTER_SET,
				"CharacterSet",
				"Coded Character Set",
				"Control functions used for the announcement, invocation or designation of coded character sets.",
				IPTC_FORMAT_BINARY, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_UNO,
				"UNO",
				"Unique Name of Object",
				"An eternal, globally unique identification for the object, independent of provider and for any media form.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 14, 80
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_ARM_ID,
				"ARMID",
				"ARM Identifier",
				"Identifies the Abstract Relationship Method (ARM).",
				IPTC_FORMAT_SHORT, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_OBJECT_ENV, IPTC_TAG_ARM_VERSION,
				"ARMVersion",
				"ARM Version",
				"Identifies the version of the Abstract Relationship Method (ARM).",
				IPTC_FORMAT_SHORT, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_RECORD_VERSION,
				"RecordVersion",
				"Record Version",
				"Identifies the version of the IIM, Part 2",
				IPTC_FORMAT_SHORT, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_OBJECT_TYPE,
				"ObjectType",
				"Object Type Reference",
				"Distinguishes between different types of objects within the IIM.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 3, 67
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_OBJECT_ATTRIBUTE,
				"ObjectAttribute",
				"Object Attribute Reference",
				"Defines the nature of the object independent of the subject.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 4, 68
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_OBJECT_NAME,
				"ObjectName",
				"Object Name",
				"A shorthand reference for the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_EDIT_STATUS,
				"EditStatus",
				"Edit Status",
				"Status of the object, according to the practice of the provider.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_EDITORIAL_UPDATE,
				"EditorialUpdate",
				"Editorial Update",
				"Indicates the type of update this object provides to a previous object.  The link to the previous object is made using the ARM.  '01' indicates an additional language.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_URGENCY,
				"Urgency",
				"Urgency",
				"Specifies the editorial urgency of content and not necessarily the envelope handling priority.  '1' is most urgent, '5' normal, and '8' least urgent.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 1, 1
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_SUBJECT_REFERENCE,
				"SubjectRef",
				"Subject Reference",
				"A structured definition of the subject matter.  It must contain an IPR, an 8 digit Subject Reference Number and an optional Subject Name, Subject Matter Name, and Subject Detail Name each separated by a colon (:).",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 13, 236
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CATEGORY,
				"Category",
				"Category",
				"Identifies the subject of the object in the opinion of the provider (Deprecated).",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 3
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_SUPPL_CATEGORY,
				"SupplCategory",
				"Supplemental Category",
				"Further refines the subject of the object (Deprecated).",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_FIXTURE_ID,
				"FixtureID",
				"Fixture Identifier",
				"Identifies objects that recur often and predictably, enabling users to immediately find or recall such an object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_KEYWORDS,
				"Keywords",
				"Keywords",
				"Used to indicate specific information retrieval words.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CONTENT_LOC_CODE,
				"ContentLocCode",
				"Content Location Code",
				"Indicates the code of a country/geographical location referenced by the content of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 3, 3
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CONTENT_LOC_NAME,
				"ContentLocName",
				"Content Location Name",
				"A full, publishable name of a country/geographical location referenced by the content of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_RELEASE_DATE,
				"ReleaseDate",
				"Release Date",
				"Designates the earliest date the provider intends the object to be used.",
				IPTC_FORMAT_DATE, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_RELEASE_TIME,
				"ReleaseTime",
				"Release Time",
				"Designates the earliest time the provider intends the object to be used.",
				IPTC_FORMAT_TIME, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 11, 11
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_EXPIRATION_DATE,
				"ExpirationDate",
				"Expiration Date",
				"Designates the latest date the provider intends the object to be used.",
				IPTC_FORMAT_DATE, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_EXPIRATION_TIME,
				"ExpirationTime",
				"Expiration Time",
				"Designates the latest time the provider intends the object to be used.",
				IPTC_FORMAT_TIME, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 11, 11
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_SPECIAL_INSTRUCTIONS,
				"SpecialInstructions",
				"Special Instructions",
				"Other editorial instructions concerning the use of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 256
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_ACTION_ADVISED,
				"ActionAdvised",
				"Action Advised",
				"The type of action that this object provides to a previous object.  '01' Object Kill, '02' Object Replace, '03' Object Append, '04' Object Reference.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_REFERENCE_SERVICE,
				"RefService",
				"Reference Service",
				"The Service Identifier of a prior envelope to which the current object refers.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 10
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_REFERENCE_DATE,
				"RefDate",
				"Reference Date",
				"The date of a prior envelope to which the current object refers.",
				IPTC_FORMAT_DATE, IPTC_OPTIONAL, IPTC_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_REFERENCE_NUMBER,
				"RefNumber",
				"Reference Number",
				"The Envelope Number of a prior envelope to which the current object refers.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_DATE_CREATED,
				"DateCreated",
				"Date Created",
				"The date the intellectual content of the object was created rather than the date of the creation of the physical representation.",
				IPTC_FORMAT_DATE, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_TIME_CREATED,
				"TimeCreated",
				"Time Created",
				"The time the intellectual content of the object was created rather than the date of the creation of the physical representation.",
				IPTC_FORMAT_TIME, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 11, 11
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_DIGITAL_CREATION_DATE,
				"DigitalCreationDate",
				"Digital Creation Date",
				"The date the digital representation of the object was created.",
				IPTC_FORMAT_DATE, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 8, 8
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_DIGITAL_CREATION_TIME,
				"DigitalCreationTime",
				"Digital Creation Time",
				"The time the digital representation of the object was created.",
				IPTC_FORMAT_TIME, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 11, 11
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_ORIGINATING_PROGRAM,
				"OriginatingProgram",
				"Originating Program",
				"The type of program used to originate the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_PROGRAM_VERSION,
				"ProgramVersion",
				"Program Version",
				"The version of the originating program.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 10
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_OBJECT_CYCLE,
				"ObjectCycle",
				"Object Cycle",
				"Where 'a' is morning, 'b' is evening, 'b' is both.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 1, 1
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_BYLINE,
				"Byline",
				"By-line",
				"Name of the creator of the object, e.g. writer, photographer or graphic artist.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_BYLINE_TITLE,
				"BylineTitle",
				"By-line Title",
				"Title of the creator or creators of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CITY,
				"City",
				"City",
				"City of object origin.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_SUBLOCATION,
				"Sublocation",
				"Sub-location",
				"The location within a city from which the object originates.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_STATE,
				"State",
				"Province/State",
				"The Province/State where the object originates.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_COUNTRY_CODE,
				"CountryCode",
				"Country Code",
				"The code of the country/primary location where the object was created.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 3, 3
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_COUNTRY_NAME,
				"CountryName",
				"Country Name",
				"The name of the country/primary location where the object was created.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_ORIG_TRANS_REF,
				"OrigTransRef",
				"Original Transmission Reference",
				"A code representing the location of original transmission.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_HEADLINE,
				"Headline",
				"Headline",
				"A publishable entry providing a synopsis of the contents of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 256
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CREDIT,
				"Credit",
				"Credit",
				"Identifies the provider of the object, not necessarily the owner/creator.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_SOURCE,
				"Source",
				"Source",
				"The original owner of the intellectual content of the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_COPYRIGHT_NOTICE,
				"CopyrightNotice",
				"Copyright Notice",
				"Any necessary copyright notice.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 128
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CONTACT,
				"Contact",
				"Contact",
				"The person or organization which can provide further background information on the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 128
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_CAPTION,
				"Caption",
				"Caption/Abstract",
				"A textual description of the data",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 2000
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_WRITER_EDITOR,
				"WriterEditor",
				"Writer/Editor",
				"The name of the person involved in the writing, editing or correcting the object or caption/abstract",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_REPEATABLE, 0, 32
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_RASTERIZED_CAPTION,
				"RasterizedCaption",
				"Rasterized Caption",
				"Contains rasterized object description and is used where characters that have not been coded are required for the caption.",
				IPTC_FORMAT_BINARY, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 7360, 7360
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_IMAGE_TYPE,
				"ImageType",
				"Image Type",
				"Indicates the data format of the image object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_IMAGE_ORIENTATION,
				"ImageOrientation",
				"Image Orientation",
				"The layout of the image area: 'P' for portrait, 'L' for landscape, and 'S' for square.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 1, 1
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_LANGUAGE_ID,
				"LanguageID",
				"Language Identifier",
				"The major national language of the object, according to the 2-letter codes of ISO 639:1988.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 3
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_AUDIO_TYPE,
				"AudioType",
				"Audio Type",
				"The number of channels and type of audio (music, text, etc.) in the object.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_AUDIO_SAMPLING_RATE,
				"AudioSamplingRate",
				"Audio Sampling Rate",
				"The sampling rate in Hz of the audio data.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 6, 6
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_AUDIO_SAMPLING_RES,
				"AudioSamplingRes",
				"Audio Sampling Resolution",
				"The number of bits in each audio sample.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_AUDIO_DURATION,
				"AudioDuration",
				"Audio Duration",
				"The running time of the audio data in the form HHMMSS.",
				IPTC_FORMAT_NUMERIC_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 6, 6
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_AUDIO_OUTCUE,
				"AudioOutcue",
				"Audio Outcue",
				"The content at the end of the audio data.",
				IPTC_FORMAT_STRING, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 64
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_PREVIEW_FORMAT,
				"PreviewFileFormat",
				"Preview File Format",
				"Binary value indicating the file format of the object preview data in dataset 2:202.",
				IPTC_FORMAT_SHORT, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_PREVIEW_FORMAT_VER,
				"PreviewFileFormatVer",
				"Preview File Format Version",
				"The version of the preview file format specified in 2:200.",
				IPTC_FORMAT_SHORT, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 2, 2
			},
			{
				IPTC_RECORD_APP_2, IPTC_TAG_PREVIEW_DATA,
				"PreviewData",
				"Preview Data",
				"The object preview data",
				IPTC_FORMAT_BINARY, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 256000
			},
			{
				IPTC_RECORD_PREOBJ_DATA, IPTC_TAG_SIZE_MODE,
				"SizeMode",
				"Size Mode",
				"Set to 0 if the size of the object is known and 1 if not known.",
				IPTC_FORMAT_BYTE, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 1, 1
			},
			{
				IPTC_RECORD_PREOBJ_DATA, IPTC_TAG_MAX_SUBFILE_SIZE,
				"MaxSubfileSize",
				"Max Subfile Size",
				"The maximum size for a subfile dataset (8:10) containing a portion of the object data.",
				IPTC_FORMAT_LONG, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 4, 4
			},
			{
				IPTC_RECORD_PREOBJ_DATA, IPTC_TAG_SIZE_ANNOUNCED,
				"ObjectSizeAnnounced",
				"Object Size Announced",
				"The total size of the object data if it is known.",
				IPTC_FORMAT_LONG, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 4, 4
			},
			{
				IPTC_RECORD_PREOBJ_DATA, IPTC_TAG_MAX_OBJECT_SIZE,
				"MaxObjectSize",
				"Maximum Object Size",
				"The largest possible size of the object if the size is not known.",
				IPTC_FORMAT_LONG, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 4, 4
			},
			{
				IPTC_RECORD_OBJ_DATA, IPTC_TAG_SUBFILE,
				"Subfile",
				"Subfile",
				"The object data itself.  Subfiles must be sequential so that the subfiles may be reassembled.",
				IPTC_FORMAT_BINARY, IPTC_MANDATORY, IPTC_REPEATABLE, 0, UINT32_MAX
			},
			{
				IPTC_RECORD_POSTOBJ_DATA, IPTC_TAG_CONFIRMED_DATA_SIZE,
				"ConfirmedDataSize",
				"Confirmed Data Size",
				"Total size of the object data.",
				IPTC_FORMAT_LONG, IPTC_MANDATORY, IPTC_NOT_REPEATABLE, 4, 4
			},
			{0, 0, NULL, NULL, NULL, IPTC_FORMAT_UNKNOWN, IPTC_OPTIONAL, IPTC_NOT_REPEATABLE, 0, 0}
		};

		static const lf_iptc_tag_info* find_tag_info(enum iptc_record r, enum iptc_tag t)
		{
			const lf_iptc_tag_info* p;
			for (p = iptc_tag_table; p->record != 0; ++p)
			{
				if (r == p->record && t == p->tag)
				{
					return p;
				}
			}

			return NULL;
		}

		/* IPTC records carry no dependable encoding marker, so text that is not valid UTF-8 is read as Windows-1252 - what Photoshop and the
		   wire services wrote for years, and what ExifTool assumes. Its curly quotes, dashes and euro sit at 0x80 to 0x9F, where Latin-1 has
		   only controls. */
		static dd_string decode_iptc_text(dd_arena* arena, dd_view_u8 bytes)
		{
			return lf_text_from_utf8_or_1252(arena, bytes);
		}

		/* A dataset's text is padded with NULs, which go; its spaces stay. */
		static dd_string strip_nul(dd_string s)
		{
			size_t start = 0;
			size_t end = s.len;
			while (start < end && s.p[start] == 0)
			{
				++start;
			}
			while (end > start && s.p[end - 1] == 0)
			{
				--end;
			}
			return lf_string_sub(s, start, end - start);
		}

		/* The bytes trim removes: whitespace and NUL, as the EXIF and IPTC text rules take them. */
		static bool is_trim_space(uint8_t c)
		{
			return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\v' || c == 0;
		}

		static dd_string trim_text(dd_string s)
		{
			size_t start = 0;
			size_t end = s.len;
			while (start < end && is_trim_space(s.p[start]))
			{
				++start;
			}
			while (end > start && is_trim_space(s.p[end - 1]))
			{
				--end;
			}
			return lf_string_sub(s, start, end - start);
		}

		static dd_string iptc_string(dd_arena* arena, dd_view_u8 bytes)
		{
			return strip_nul(decode_iptc_text(arena, bytes));
		}

		/* IPTC ends its lines with CR, read as LF. */
		static dd_string iptc_multiline(dd_arena* arena, dd_view_u8 bytes)
		{
			const dd_string text = decode_iptc_text(arena, bytes);
			const dd_slice_u8 out = dd_arena_bytes(arena, text.len);
			size_t i;
			dd_string none = {NULL, 0};

			if (out.p == NULL && text.len != 0)
			{
				return none;
			}
			for (i = 0; i < text.len; ++i)
			{
				out.p[i] = text.p[i] == '\r' ? '\n' : text.p[i];
			}
			return strip_nul(lf_string_make(out.p, text.len));
		}

		/* Walks the datasets in an IPTC binary block and calls visit with the record, dataset and bytes of each non-empty payload. Lengths
		   are attacker controlled, so a malformed or over-long header stops the walk rather than being trusted. */
		typedef void (*lf_iptc_visitor)(void* ctx, uint8_t record, uint8_t number, dd_view_u8 data);

		static void walk_iptc_datasets(dd_view_u8 block, lf_iptc_visitor visit, void* ctx)
		{
			size_t i = 0;
			lf_iim_header h;

			/* Find the beginning of the IPTC portion of the binary data. */
			while (i + 1 < block.len && (block.p[i] != 0x1c || block.p[i + 1] != 0x02))
			{
				i += 1;
			}

			while (lf_read_iim_header(block, i, &h))
			{
				/* The largest dataset the IIM allows. */
				if (h.length > 256000)
				{
					break;
				}

				if (h.length > 0)
				{
					visit(ctx, h.record, h.number, lf_view_u8_sub(block, h.data_offset, h.length));
				}

				i = h.data_offset + h.length;
			}
		}

		static void assign_if_set(dd_string* field, dd_string value)
		{
			if (value.len != 0)
			{
				*field = value;
			}
		}

		static bool string_list_push(dd_arena* arena, dd_string** items, size_t* count, size_t* cap, dd_string value)
		{
			void* grown = *items;
			dd_string* slot = (dd_string*)lf_draft_push(arena, &grown, count, cap, sizeof(dd_string), _Alignof(dd_string));
			*items = (dd_string*)grown;
			if (slot == NULL)
			{
				return false;
			}
			*slot = value;
			return true;
		}

	/* The scratch arena a call drafts in: the caller's, given back to its mark when the call returns. */
	static dd_arena* scratch_begin(dd_arena* scratch, dd_arena_mark* mark)
	{
		*mark = dd_arena_save(scratch);
		return scratch;
	}

	static void scratch_end(dd_arena* scratch, dd_arena_mark mark)
	{
		dd_arena_restore(scratch, mark);
	}

	/* The fields an organizer files, as the walk over the datasets finds them. */
	typedef struct lf_iptc_fields_draft
	{
		dd_string* keywords;
		size_t keyword_count;
		size_t keyword_cap;
		dd_string* bylines;
		size_t byline_count;
		size_t byline_cap;
		dd_string object_name;
		dd_string caption;
		dd_string city;
		dd_string state;
		dd_string country;
		dd_string credit;
		dd_string source;
		dd_string copyright;
		dd_string date_created;
		dd_string time_created;
		dd_string digital_creation_date;
		dd_string digital_creation_time;
	} lf_iptc_fields_draft;

	typedef struct lf_iptc_read_state
	{
		dd_arena* arena;
		lf_iptc_fields_draft* draft;
		bool failed;
	} lf_iptc_read_state;

	static void read_visit(void* ctx, uint8_t record, uint8_t dataset, dd_view_u8 bytes)
	{
		lf_iptc_read_state* s = (lf_iptc_read_state*)ctx;
		lf_iptc_fields_draft* d = s->draft;
		dd_arena* arena = s->arena;

		if (record != IPTC_RECORD_APP_2)
		{
			return;
		}

		switch (dataset)
		{
		case IPTC_TAG_KEYWORDS:
			if (!string_list_push(arena, &d->keywords, &d->keyword_count, &d->keyword_cap, iptc_string(arena, bytes)))
			{
				s->failed = true;
			}
			break;
		case IPTC_TAG_BYLINE:
			if (!string_list_push(arena, &d->bylines, &d->byline_count, &d->byline_cap, iptc_string(arena, bytes)))
			{
				s->failed = true;
			}
			break;
		case IPTC_TAG_CAPTION: assign_if_set(&d->caption, iptc_multiline(arena, bytes)); break;
		case IPTC_TAG_OBJECT_NAME: assign_if_set(&d->object_name, iptc_string(arena, bytes)); break;
		case IPTC_TAG_CITY: assign_if_set(&d->city, iptc_string(arena, bytes)); break;
		case IPTC_TAG_STATE: assign_if_set(&d->state, iptc_string(arena, bytes)); break;
		case IPTC_TAG_COUNTRY_NAME: assign_if_set(&d->country, iptc_string(arena, bytes)); break;
		case IPTC_TAG_CREDIT: assign_if_set(&d->credit, iptc_string(arena, bytes)); break;
		case IPTC_TAG_SOURCE: assign_if_set(&d->source, iptc_string(arena, bytes)); break;
		case IPTC_TAG_COPYRIGHT_NOTICE: assign_if_set(&d->copyright, iptc_string(arena, bytes)); break;
		case IPTC_TAG_DATE_CREATED: d->date_created = trim_text(lf_string_make(bytes.p, bytes.len)); break;
		case IPTC_TAG_TIME_CREATED: d->time_created = trim_text(lf_string_make(bytes.p, bytes.len)); break;
		case IPTC_TAG_DIGITAL_CREATION_DATE: d->digital_creation_date = trim_text(lf_string_make(bytes.p, bytes.len)); break;
		case IPTC_TAG_DIGITAL_CREATION_TIME: d->digital_creation_time = trim_text(lf_string_make(bytes.p, bytes.len)); break;
		default: break;
		}
	}

	static void layout_iptc_fields(dd_packer* p, const void* draft)
	{
		const lf_iptc_fields_draft* d = (const lf_iptc_fields_draft*)draft;
		const dd_ref root = dd_pack_space(p, sizeof(lf_iptc_fields), _Alignof(lf_iptc_fields));
		lf_iptc_fields* r = (lf_iptc_fields*)dd_packer_at(p, root);
		const dd_span keywords = dd_pack_array(p, d->keyword_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* keyword_refs = (dd_ref*)dd_packer_records(p, keywords);
		const dd_span bylines = dd_pack_array(p, d->byline_count, sizeof(dd_ref), _Alignof(dd_ref));
		dd_ref* byline_refs = (dd_ref*)dd_packer_records(p, bylines);
		size_t i;
		dd_ref object_name;
		dd_ref caption;
		dd_ref city;
		dd_ref state;
		dd_ref country;
		dd_ref credit;
		dd_ref source;
		dd_ref copyright;
		dd_ref date_created;
		dd_ref time_created;
		dd_ref digital_creation_date;
		dd_ref digital_creation_time;

		for (i = 0; i < d->keyword_count; ++i)
		{
			const dd_ref text = dd_pack_string(p, d->keywords[i]);
			if (keyword_refs != NULL)
			{
				keyword_refs[i] = text;
			}
		}
		for (i = 0; i < d->byline_count; ++i)
		{
			const dd_ref text = dd_pack_string(p, d->bylines[i]);
			if (byline_refs != NULL)
			{
				byline_refs[i] = text;
			}
		}

		object_name = dd_pack_string(p, d->object_name);
		caption = dd_pack_string(p, d->caption);
		city = dd_pack_string(p, d->city);
		state = dd_pack_string(p, d->state);
		country = dd_pack_string(p, d->country);
		credit = dd_pack_string(p, d->credit);
		source = dd_pack_string(p, d->source);
		copyright = dd_pack_string(p, d->copyright);
		date_created = dd_pack_string(p, d->date_created);
		time_created = dd_pack_string(p, d->time_created);
		digital_creation_date = dd_pack_string(p, d->digital_creation_date);
		digital_creation_time = dd_pack_string(p, d->digital_creation_time);

		if (r == NULL)
		{
			return;
		}
		r->keywords = keywords;
		r->bylines = bylines;
		r->object_name = object_name;
		r->caption = caption;
		r->city = city;
		r->state = state;
		r->country = country;
		r->credit = credit;
		r->source = source;
		r->copyright = copyright;
		r->date_created = date_created;
		r->time_created = time_created;
		r->digital_creation_date = digital_creation_date;
		r->digital_creation_time = digital_creation_time;
	}

	_Static_assert(sizeof(lf_iptc_fields) == 128, "lf_iptc_fields is 128 bytes: the block's record depends on it");

	const lf_iptc_fields* lf_iptc_read_in(dd_arena* arena, dd_view_u8 block)
	{
		dd_allocator alloc = lf_arena_allocator(arena);
		dd_pack pack = dd_pack_alloc(&alloc);
		lf_iptc_fields_draft draft;
		lf_iptc_read_state state;
		const dd_block* b = NULL;

		memset(&draft, 0, sizeof draft);
		state.arena = arena;
		state.draft = &draft;
		state.failed = false;
		walk_iptc_datasets(block, read_visit, &state);
		if (state.failed || arena->failed ||
		    dd_pack_make(layout_iptc_fields, &draft, LF_IPTC_FIELDS_MAGIC, LF_IPTC_FIELDS_VERSION, &pack, &b) != DD_OK)
		{
			arena->failed = true;
			return NULL;
		}
		return (const lf_iptc_fields*)b;
	}

	dd_status lf_read_iptc(dd_view_u8 block, dd_arena* scratch, dd_pack* pack, const lf_iptc_fields** out, dd_error* error)
	{
		dd_arena_mark mark;
		dd_arena* arena;
		lf_iptc_fields_draft draft;
		lf_iptc_read_state state;
		const dd_block* b = NULL;
		dd_status status;

		if (out == NULL || pack == NULL)
		{
			return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
		}
		if (scratch == NULL)
		{
			return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
		}
		arena = scratch_begin(scratch, &mark);

		memset(&draft, 0, sizeof draft);
		state.arena = arena;
		state.draft = &draft;
		state.failed = false;
		walk_iptc_datasets(block, read_visit, &state);

		if (state.failed || arena->failed)
		{
			const dd_status refused = lf_arena_status(arena);
			scratch_end(scratch, mark);
			return lf_fail(error, refused, "the IPTC fields would not fit in scratch");
		}

		status = dd_pack_make(layout_iptc_fields, &draft, LF_IPTC_FIELDS_MAGIC, LF_IPTC_FIELDS_VERSION, pack, &b);
		scratch_end(scratch, mark);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the IPTC fields could not be packed");
		}

		*out = (const lf_iptc_fields*)b;
		return DD_OK;
	}

	typedef struct lf_iptc_listing_row
	{
		dd_string title;
		dd_string value;
		uint8_t record;
		uint8_t dataset;
	} lf_iptc_listing_row;

	typedef struct lf_iptc_listing_draft
	{
		lf_iptc_listing_row* rows;
		size_t count;
		size_t cap;
	} lf_iptc_listing_draft;

	typedef struct lf_iptc_list_state
	{
		dd_arena* arena;
		lf_iptc_listing_draft* draft;
		bool failed;
	} lf_iptc_list_state;

	/* A number as decimal text, in arena. */
	static dd_string decimal_text(dd_arena* arena, uint64_t n)
	{
		const dd_slice_u8 storage = dd_arena_bytes(arena, 21);
		lf_string_buf b;
		if (storage.p == NULL)
		{
			return lf_string_make(NULL, 0);
		}
		b = lf_string_buf_make(storage);
		lf_string_buf_add_u64(&b, n);
		return lf_string_buf_text(&b);
	}

	static void list_visit(void* ctx, uint8_t record, uint8_t dataset, dd_view_u8 bytes)
	{
		lf_iptc_list_state* s = (lf_iptc_list_state*)ctx;
		const lf_iptc_tag_info* info = find_tag_info((enum iptc_record)record, (enum iptc_tag)dataset);
		dd_string value;
		lf_iptc_listing_row row;
		void* grown;
		lf_iptc_listing_row* slot;

		/* Preview images and the coded character set escape are binary; rendering them as text fills a listing with unreadable bytes. */
		if (info != NULL && info->format == IPTC_FORMAT_BINARY)
		{
			return;
		}

		if (info != NULL && (info->format == IPTC_FORMAT_BYTE || info->format == IPTC_FORMAT_SHORT || info->format == IPTC_FORMAT_LONG))
		{
			uint64_t n = 0;
			size_t b;
			for (b = 0; b < bytes.len && b < 8; ++b)
			{
				n = n << 8 | bytes.p[b];
			}
			value = decimal_text(s->arena, n);
		}
		else
		{
			value = strip_nul(decode_iptc_text(s->arena, bytes));
		}

		if (value.len == 0)
		{
			return;
		}

		row.title = info != NULL ? dd_string_cstr(info->title) : dd_string_cstr("?");
		row.value = value;
		row.record = record;
		row.dataset = dataset;

		grown = s->draft->rows;
		slot = (lf_iptc_listing_row*)lf_draft_push(s->arena, &grown, &s->draft->count, &s->draft->cap, sizeof(lf_iptc_listing_row),
		                                           _Alignof(lf_iptc_listing_row));
		s->draft->rows = (lf_iptc_listing_row*)grown;
		if (slot == NULL)
		{
			s->failed = true;
		}
		else
		{
			*slot = row;
		}
	}

	static void layout_iptc_listing(dd_packer* p, const void* draft)
	{
		const lf_iptc_listing_draft* d = (const lf_iptc_listing_draft*)draft;
		const dd_ref root = dd_pack_space(p, sizeof(lf_iptc_listing), _Alignof(lf_iptc_listing));
		lf_iptc_listing* r = (lf_iptc_listing*)dd_packer_at(p, root);
		const dd_span entries = dd_pack_array(p, d->count, sizeof(lf_iptc_listing_entry), _Alignof(lf_iptc_listing_entry));
		lf_iptc_listing_entry* out = (lf_iptc_listing_entry*)dd_packer_records(p, entries);
		size_t i;

		for (i = 0; i < d->count; ++i)
		{
			const lf_iptc_listing_row* row = &d->rows[i];
			const dd_ref title = dd_pack_string(p, row->title);
			const dd_ref value = dd_pack_string(p, row->value);
			if (out != NULL)
			{
				out[i].title = title;
				out[i].value = value;
				out[i].record = row->record;
				out[i].dataset = row->dataset;
			}
		}

		if (r != NULL)
		{
			r->entries = entries;
		}
	}

	_Static_assert(sizeof(lf_iptc_listing) == 24, "lf_iptc_listing is 24 bytes: the block's record depends on it");
	_Static_assert(sizeof(lf_iptc_listing_entry) == 24, "lf_iptc_listing_entry is 24 bytes: the block's record depends on it");

	dd_status lf_list_iptc(dd_view_u8 block, dd_arena* scratch, dd_pack* pack, const lf_iptc_listing** out,
	                       dd_error* error)
	{
		dd_arena_mark mark;
		dd_arena* arena;
		lf_iptc_listing_draft draft;
		lf_iptc_list_state state;
		const dd_block* b = NULL;
		dd_status status;

		if (out == NULL || pack == NULL)
		{
			return lf_fail(error, DD_INVALID_ARGUMENT, "the result is required");
		}
		if (scratch == NULL)
		{
			return lf_fail(error, DD_INVALID_ARGUMENT, "scratch is required");
		}
		arena = scratch_begin(scratch, &mark);

		memset(&draft, 0, sizeof draft);
		state.arena = arena;
		state.draft = &draft;
		state.failed = false;
		walk_iptc_datasets(block, list_visit, &state);

		if (state.failed || arena->failed)
		{
			const dd_status refused = lf_arena_status(arena);
			scratch_end(scratch, mark);
			return lf_fail(error, refused, "the IPTC listing would not fit in scratch");
		}

		status = dd_pack_make(layout_iptc_listing, &draft, LF_IPTC_LISTING_MAGIC, LF_IPTC_LISTING_VERSION, pack, &b);
		scratch_end(scratch, mark);
		if (status != DD_OK)
		{
			return lf_fail(error, status, "the IPTC listing could not be packed");
		}

		*out = (const lf_iptc_listing*)b;
		return DD_OK;
	}

	size_t lf_iptc_text(dd_view_u8 bytes, dd_slice_u8 out)
	{
		uint8_t unit[4];
		size_t n = 0;
		size_t at = 0;
		size_t i;

		/* As decode_iptc_text reads it - UTF-8 where it is valid, else Windows-1252 - measured, then written when out holds it. */
		if (bytes.len == 0 || lf_text_is_utf8(bytes.p, bytes.len))
		{
			if (bytes.len != 0 && bytes.len <= out.len)
			{
				memcpy(out.p, bytes.p, bytes.len);
			}
			return bytes.len;
		}
		for (i = 0; i < bytes.len; ++i)
		{
			n += lf_text_put_utf8(unit, lf_text_windows_1252(bytes.p[i]));
		}
		if (n <= out.len)
		{
			for (i = 0; i < bytes.len; ++i)
			{
				at += lf_text_put_utf8(out.p + at, lf_text_windows_1252(bytes.p[i]));
			}
		}
		return n;
	}
	bool lf_read_iim_header(dd_view_u8 block, size_t offset, lf_iim_header* out)
	{
		const size_t size = block.len;
		size_t field;
		size_t octets;
		size_t b;

		if (offset >= size || size - offset < 5 || block.p[offset] != 0x1C)
		{
			return false;
		}

		out->record = block.p[offset + 1];
		out->number = block.p[offset + 2];
		out->data_offset = offset + 5;
		out->length = 0;

		field = (size_t)block.p[offset + 3] << 8 | block.p[offset + 4];

		if (field & 0x8000)
		{
			/* IIM 4.1: with the top bit set, the low 15 bits of the size field are not the size - they count the octets that hold it, which
			   follow the field. Zero octets describe no length, and more than four exceed what a reader can hold. */
			octets = field & 0x7FFF;
			if (octets == 0 || octets > 4 || octets > size - out->data_offset)
			{
				return false;
			}

			for (b = 0; b < octets; ++b)
			{
				out->length = out->length << 8 | block.p[out->data_offset + b];
			}
			out->data_offset += octets;
		}
		else
		{
			out->length = field;
		}

		return out->length <= size - out->data_offset;
	}

	bool lf_parse_iptc(dd_view_u8 block, dd_arena* arena, lf_iptc_dataset_list* out)
	{
		size_t i = 0;
		lf_iim_header h;

		while (lf_read_iim_header(block, i, &h))
		{
			void* grown = out->p;
			lf_iptc_dataset* slot = (lf_iptc_dataset*)lf_draft_push(arena, &grown, &out->len, &out->cap, sizeof(lf_iptc_dataset),
			                                                        _Alignof(lf_iptc_dataset));
			out->p = (lf_iptc_dataset*)grown;
			if (slot == NULL)
			{
				return false;
			}

			slot->record = h.record;
			slot->number = h.number;
			slot->data = lf_view_u8_sub(block, h.data_offset, h.length);
			i = h.data_offset + h.length;
		}

		return true;
	}

	dd_view_u8 lf_serialize_iptc(const lf_iptc_dataset_list* datasets, dd_arena* arena)
	{
		lf_byte_list out = {NULL, 0, 0};
		size_t i;

		for (i = 0; i < datasets->len; ++i)
		{
			const lf_iptc_dataset* d = &datasets->p[i];
			const uint8_t head[3] = {0x1C, d->record, d->number};
			const uint8_t short_size[2] = {(uint8_t)(d->data.len >> 8), (uint8_t)d->data.len};
			const uint8_t long_size[2] = {0x80, 0x04};

			if (!lf_byte_list_append(arena, &out, lf_view_u8_make(head, 3)))
			{
				return lf_view_u8_make(NULL, 0);
			}
			if (d->data.len < 0x8000)
			{
				if (!lf_byte_list_append(arena, &out, lf_view_u8_make(short_size, 2)))
				{
					return lf_view_u8_make(NULL, 0);
				}
			}
			else
			{
				if (!lf_byte_list_append(arena, &out, lf_view_u8_make(long_size, 2)))
				{
					return lf_view_u8_make(NULL, 0);
				}
				if (!lf_byte_list_append_be32(arena, &out, (uint32_t)d->data.len))
				{
					return lf_view_u8_make(NULL, 0);
				}
			}
			if (!lf_byte_list_append(arena, &out, d->data))
			{
				return lf_view_u8_make(NULL, 0);
			}
		}

		return lf_view_u8_make(out.p, out.len);
	}

	/* A resource's data replaced where one of its id stands, or added as a resource with no name. */
	static bool set_resource(dd_arena* arena, lf_photoshop_resource_list* resources, uint16_t id, dd_view_u8 data)
	{
		lf_photoshop_resource* existing = lf_find_photoshop_resource(resources, id);
		dd_slice_u8 copy = dd_arena_bytes(arena, data.len);
		void* grown;
		lf_photoshop_resource* slot;

		if (copy.p == NULL && data.len != 0)
		{
			return false;
		}
		if (data.len != 0)
		{
			memcpy(copy.p, data.p, data.len);
		}

		if (existing != NULL)
		{
			existing->data = lf_slice_u8_view(copy);
			return true;
		}

		grown = resources->p;
		slot = (lf_photoshop_resource*)lf_draft_push(arena, &grown, &resources->len, &resources->cap, sizeof(lf_photoshop_resource),
		                                             _Alignof(lf_photoshop_resource));
		resources->p = (lf_photoshop_resource*)grown;
		if (slot == NULL)
		{
			return false;
		}
		slot->id = id;
		slot->data = lf_slice_u8_view(copy);
		return true;
	}

	bool lf_set_iptc_resources(lf_photoshop_resource_list* resources, dd_view_u8 iptc, dd_arena* arena)
	{
		uint8_t digest[16];

		if (!set_resource(arena, resources, 0x0404, iptc))
		{
			return false;
		}
		lf_md5(iptc, digest);
		return set_resource(arena, resources, 0x0425, lf_view_u8_make(digest, sizeof digest));
	}

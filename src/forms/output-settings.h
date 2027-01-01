/******************************************************************************
	Copyright (C) 2016-2024 DistroAV <contact@distroav.org>

	This program is free software; you can redistribute it and/or
	modify it under the terms of the GNU General Public License
	as published by the Free Software Foundation; either version 2
	of the License, or (at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program; if not, see <https://www.gnu.org/licenses/>.
******************************************************************************/

#pragma once

#include "ui_output-settings.h"

#include <QHash>
#include <QVariant>

class OutputSettings : public QDialog {
	Q_OBJECT
public:
	explicit OutputSettings(QWidget *parent = 0);
	void showEvent(QShowEvent *event);
	void toggleShowHide();
	void updateThemeIcons();

private slots:
	void onFormAccepted();
	void onConfigChanged();

private:
	// With reloadFields false, fields holding an edit that is not saved yet are left alone.
	void refreshUI(bool reloadFields = true);
	QVariant fieldValue(QWidget *field) const;
	bool updateField(QWidget *field, const QVariant &saved, bool reload);
	void updateButtons();

private:
	std::unique_ptr<Ui::OutputSettings> ui;
	// The saved value each field was last given; a field showing anything else has been edited.
	QHash<QWidget *, QVariant> savedValues;
	QString closeText;
};

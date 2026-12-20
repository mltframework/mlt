/*
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <QtTest>

#include <framework/mlt.h>

// Counts how many times the cache destroyed it.
struct Data
{
    int destroyed = 0;
    static void destroy(void *data) { ++static_cast<Data *>(data)->destroyed; }
};

// Closes the cache at the end of a test. Declare it after the data, which must outlive it.
struct Cache
{
    mlt_cache cache = mlt_cache_init();
    ~Cache() { mlt_cache_close(cache); }
    void put(void *object, Data &data)
    {
        mlt_cache_put(cache, object, &data, sizeof(data), Data::destroy);
    }
    mlt_cache_item get(void *object) { return mlt_cache_get(cache, object); }
    void purge(void *object) { mlt_cache_purge(cache, object); }
};

static void *dataOf(mlt_cache_item item)
{
    return mlt_cache_item_data(item, nullptr);
}

class TestCache : public QObject
{
    Q_OBJECT

private Q_SLOTS:

    void PurgeDestroysUnreferencedData()
    {
        int object;
        Data data;
        Cache cache;
        cache.put(&object, data);
        QCOMPARE(data.destroyed, 0);
        cache.purge(&object);
        QCOMPARE(data.destroyed, 1);
        QVERIFY(!cache.get(&object));
    }

    void ReferenceKeepsPurgedData()
    {
        int object;
        Data data;
        Cache cache;
        cache.put(&object, data);
        mlt_cache_item item = cache.get(&object);
        cache.purge(&object);

        // The object is gone, but whoever got the data can still use it.
        QCOMPARE(data.destroyed, 0);
        QCOMPARE(dataOf(item), static_cast<void *>(&data));
        QVERIFY(!cache.get(&object));
        mlt_cache_item_close(item);
        QCOMPARE(data.destroyed, 1);
    }

    // An object can be closed while frames still refer to its data, and a new object can
    // be created at the same address. Closing the frames must not affect the new object.
    void OldReferencesDoNotReleaseDataOfNewObjectAtSameAddress()
    {
        int object;
        Data oldData, newData;
        Cache cache;
        cache.put(&object, oldData);
        mlt_cache_item oldItem1 = cache.get(&object);
        mlt_cache_item oldItem2 = cache.get(&object);
        cache.purge(&object);

        cache.put(&object, newData);
        mlt_cache_item newItem = cache.get(&object);
        QCOMPARE(dataOf(newItem), static_cast<void *>(&newData));
        QCOMPARE(dataOf(oldItem1), static_cast<void *>(&oldData));

        mlt_cache_item_close(oldItem1);
        QCOMPARE(oldData.destroyed, 0);
        mlt_cache_item_close(oldItem2);
        QCOMPARE(oldData.destroyed, 1);

        QCOMPARE(newData.destroyed, 0);
        QCOMPARE(dataOf(newItem), static_cast<void *>(&newData));
        mlt_cache_item_close(newItem);
        QCOMPARE(newData.destroyed, 0);
        cache.purge(&object);
        QCOMPARE(newData.destroyed, 1);
        QCOMPARE(oldData.destroyed, 1);
    }

    void ReplacingDataKeepsReferencesToOldData()
    {
        int object;
        Data oldData, newData;
        Cache cache;
        cache.put(&object, oldData);
        mlt_cache_item oldItem = cache.get(&object);
        cache.put(&object, newData);
        QCOMPARE(oldData.destroyed, 0);
        QCOMPARE(dataOf(oldItem), static_cast<void *>(&oldData));
        mlt_cache_item_close(oldItem);
        QCOMPARE(oldData.destroyed, 1);
        QCOMPARE(newData.destroyed, 0);
        cache.purge(&object);
        QCOMPARE(newData.destroyed, 1);
    }

    // Data flushed by newer entries is still found as long as it is in use. Otherwise its
    // owner would create it again, and could not detach it when closing.
    void FlushedDataIsFoundWhileReferenced()
    {
        int objects[3];
        Data data[3];
        Cache cache;
        mlt_cache_set_size(cache.cache, 2);
        cache.put(&objects[0], data[0]);
        mlt_cache_item item = cache.get(&objects[0]);
        cache.put(&objects[1], data[1]);
        cache.put(&objects[2], data[2]);

        mlt_cache_item again = cache.get(&objects[0]);
        QVERIFY(again);
        QCOMPARE(dataOf(again), static_cast<void *>(&data[0]));
        mlt_cache_item_close(again);
        QCOMPARE(data[0].destroyed, 0);
        mlt_cache_item_close(item);
        QCOMPARE(data[0].destroyed, 1);
        QVERIFY(!cache.get(&objects[0]));
        QCOMPARE(data[1].destroyed, 0);
        QCOMPARE(data[2].destroyed, 0);
    }
};

QTEST_APPLESS_MAIN(TestCache)

#include "test_cache.moc"

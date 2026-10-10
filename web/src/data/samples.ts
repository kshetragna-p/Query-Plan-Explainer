/**
 * The sample query library.
 *
 * Every entry says what it demonstrates, because a list of queries without that is
 * just a list of queries. The `demonstrates` text describes the *mechanism* a user
 * should go looking for in the output — it does not claim a result. Nothing here
 * promises a cost saving or a row count: those come from the engine when the user
 * presses Analyze, and if the engine's answer disagrees with the description then the
 * description is what is wrong.
 *
 * They bind against the real schema (`db/schema.sql`), which `qpe-pg` reads from
 * `information_schema`, so each one is also valid PostgreSQL and the comparison tab
 * works for all of them.
 */

export interface SampleQuery {
  id: string;
  label: string;
  /** What to look for in the output. Never a claim about the numbers. */
  demonstrates: string;
  sql: string;
}

export const SAMPLE_QUERIES: readonly SampleQuery[] = [
  {
    id: 'scan',
    label: '1. Simple scan',
    demonstrates:
      'The smallest possible plan: one sequential scan under one projection. Start ' +
      'here to see what the physical plan, the cost breakdown and the statistics ' +
      'panel look like with nothing else going on.',
    sql: 'SELECT name, email FROM users',
  },
  {
    id: 'filter',
    label: '2. Filter on one table',
    demonstrates:
      'A WHERE clause becomes a Filter above the scan. The Cost Analysis tab shows ' +
      'the selectivity the estimator derived from the column statistics, and the ' +
      'confidence marker says whether it came from real statistics or a default.',
    sql: "SELECT name, age, city\nFROM users\nWHERE age > 30 AND city = 'city_3'",
  },
  {
    id: 'pushdown',
    label: '3. Predicate pushdown across a join',
    demonstrates:
      'Both predicates are written above the join and belong below it. Compare the ' +
      'Logical Plan and Optimized Plan tabs: each filter moves to the table it ' +
      'constrains, and the Optimization tab names the rule that moved it and why.',
    sql:
      'SELECT u.name, o.amount\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      'WHERE u.age > 25 AND o.amount > 100',
  },
  {
    id: 'pruning',
    label: '4. Projection pruning',
    demonstrates:
      'The query reads two narrow columns from wide tables. Column pruning inserts ' +
      'projections below the join so the join carries fewer columns. Look for the ' +
      'ColumnsPruned events and the projection nodes that appear in the optimized plan.',
    sql:
      'SELECT u.name\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      "WHERE o.status = 'paid'",
  },
  {
    id: 'three-table',
    label: '5. Three-table join',
    demonstrates:
      'Three relations means the join-order DP has a real choice to make. The ' +
      'Optimization tab shows the order it selected and the estimated cost that ' +
      'decided it; the Physical Plan tab shows which side each hash table is built on.',
    sql:
      'SELECT u.name, p.name, i.quantity\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      'JOIN order_items i ON i.order_id = o.id\n' +
      'JOIN products p ON p.id = i.product_id\n' +
      'WHERE u.age > 40',
  },
  {
    id: 'aggregate',
    label: '6. GROUP BY and aggregation',
    demonstrates:
      'An Aggregate is a blocking operator: it cannot emit its first row until it has ' +
      'consumed its last input row. The Cost Analysis tab shows that as a startup ' +
      'cost equal to the total cost, which is what makes LIMIT useless above it.',
    sql:
      'SELECT u.city, COUNT(*)\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      'WHERE o.amount > 50\n' +
      'GROUP BY u.city',
  },
  {
    id: 'order-limit',
    label: '7. ORDER BY with LIMIT',
    demonstrates:
      'A Sort is blocking too, so the LIMIT above it cannot avoid the sort — only the ' +
      'work after it. Compare the startup and total costs on the Sort and Limit nodes ' +
      'to see the model charge for that.',
    sql:
      'SELECT u.name, o.amount\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      'ORDER BY o.amount DESC\n' +
      'LIMIT 10',
  },
  {
    id: 'or-condition',
    label: '8. OR across two columns',
    demonstrates:
      'An OR cannot be pushed to either side of the join, and the Optimization tab ' +
      'reports it as Blocked with the reason. It also exercises the OR selectivity ' +
      'formula, p1 + p2 - p1·p2, which assumes the two predicates are independent.',
    sql:
      'SELECT u.name, o.amount\n' +
      'FROM users u\n' +
      'JOIN orders o ON u.id = o.user_id\n' +
      "WHERE u.city = 'city_0' OR o.status = 'pending'",
  },
  {
    id: 'skew',
    label: '9. Where the estimator is wrong',
    demonstrates:
      "A deliberately skewed column. Our estimator assumes values are uniformly " +
      'distributed, so it divides by the distinct count and gets the average. Run the ' +
      'PostgreSQL tab with EXPLAIN ANALYZE to see the actual row count beside ours — ' +
      'this is the sample that shows the uniformity assumption failing.',
    sql: "SELECT id, name FROM users WHERE city = 'city_0'",
  },
  {
    id: 'unsupported',
    label: '10. Outside the supported subset',
    demonstrates:
      'Not every query plans. A LEFT JOIN is outside the frozen SQL subset, and the ' +
      'engine says so with a position and a hint rather than misparsing it. Use this ' +
      'to see what the error path looks like.',
    sql: 'SELECT u.name, o.amount\nFROM users u\nLEFT JOIN orders o ON u.id = o.user_id',
  },
] as const;

export const DEFAULT_SAMPLE_ID = 'pushdown';

export function sampleById(id: string): SampleQuery | undefined {
  return SAMPLE_QUERIES.find((sample) => sample.id === id);
}

export function defaultSample(): SampleQuery {
  // The list is a non-empty literal, but `noUncheckedIndexedAccess` is on and is right
  // to be: this function should not be the thing that assumes it.
  const found = sampleById(DEFAULT_SAMPLE_ID) ?? SAMPLE_QUERIES[0];
  if (!found) {
    throw new Error('The sample query library is empty.');
  }
  return found;
}
